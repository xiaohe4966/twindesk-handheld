# TwinDesk 掌机端客户端（twindesk-handheld）

把 R36MAX2（EmuELEC，RK3566，aarch64）这类 Linux 掌机变成 TwinDesk 的远程控制器：
**摇杆当鼠标、按键当键盘**，远程操作一台 Mac。基于 [TwinDesk](https://github.com/InukaAsith/TwinDesk)
的开源桌面点对点协议（GPL-3.0），用 C 从零实现客户端。

## 当前状态

| 模块 | 状态 |
|---|---|
| `src/td_crypto` — SHA-256 / HMAC / 常量时间比较 | ✅ 完成 |
| `src/td_json` — 极简 JSON 解析/构造 | ✅ 完成 |
| `src/td_ws` — TLS + WebSocket 客户端（证书指纹 pinning） | ✅ 完成 |
| `src/td_proto` — TwinDesk 协议层（发现/配对/SAS/登录/遥控消息） | ✅ 完成 |
| `tools/mock_host.js` + `tools/integration_test.js` — 端到端联调 | ✅ 完成 |
| `src/td_input` — evdev 手柄输入（FIFO 假设备验证） | ✅ 完成 |
| `src/td_ui` — SDL2 状态界面（点阵 SAS 码，无外部字体） | ✅ 完成 |
| `src/td_main` — 主循环（配对/登录状态机、修饰键、指针、背光、重连） | ✅ 完成 |
| 交叉编译与掌机部署（arm64 交叉编译 + DarkOS Finder 部署） | ✅ 完成 |
| 掌机端中文界面（内置点阵中文字库，无需外部字体） | ✅ 完成 |
| 请求电脑打开遥控开关（`pair.sync`，与官方 Android 客户端同款） | ✅ 完成 |

协议核心已与真实 Mac 端（TwinDesk 桌面版）联调通过，并用 TLS 假主机做了全链路回归。

## 构建与测试

依赖：OpenSSL 开发库、GNU Make、Node.js（仅联调工具需要）。

```sh
make test                      # 单元测试（crypto / json / proto，89 断言）
node tools/integration_test.js # 端到端：TLS 假主机 + 真 C 客户端，12 项检查
```

端到端覆盖：`pair.start → pair.nonce → pair.reveal → SAS 交叉核对 → pair.confirm
→ pair.ok → hello → welcome → remote.hello → remote.state（遥控关闭）→ pair.sync 请求开遥控
→ pair.sync 回报 → remote.hello → remote.state（allowed）→ remote.* 遥控消息 → ping/pong`。

## 目录结构

```
src/    td_crypto  td_json  td_ws  td_proto  td_input  td_ui  td_keys  td_font  td_main
test/   单元测试 + 黄金向量（由官方实现生成）
tools/  mock_host.js（TLS 假主机） it_client.c（联调客户端） integration_test.js
        gen_cn_font.py（生成内置中文点阵字库）
deploy/ build.sh（arm64 交叉编译） deploy_to_handheld.py（DarkOS Finder 部署） tdh.sh
docs/   设计与实现计划
```

## 部署到掌机

```sh
./deploy/build.sh                          # 生成 deploy/tdh（aarch64，静态链接 OpenSSL）
python3 deploy/deploy_to_handheld.py       # 上传到 192.168.2.50，注册 PORTS 菜单入口
```

然后掌机 PORTS 菜单 → 「TwinDesk 遥控」。

## 使用

**Mac 端先做两件事**，否则连上也没反应：

1. TwinDesk › Remote 页，打开开关（默认关闭）。
   掌机发现电脑没开这个开关时，会像官方 Android 客户端那样自动发
   `pair.sync` 请求电脑打开它，屏幕上会显示「正在请求电脑开启遥控」。
2. 系统设置 › 隐私与安全性 › 辅助功能，勾选 TwinDesk。

另外电脑的鼠标必须在本机（不在另一台电脑上遥控），否则电脑会回
「电脑鼠标在另一台设备上」，掌机也会把这句话显示出来。

**配对**：首次启动会扫描局域网里的 Mac，掌机屏幕显示 6 位数字，与 Mac 上 TwinDesk
配对窗口的数字核对一致后，按掌机 START 确认。之后 token 存在 `/ports/tdh/config.json`，
再连无需配对。

**按键表**

| 掌机键 | Mac 上 |
|---|---|
| 左摇杆 / 右摇杆 | 鼠标移动 |
| A | 鼠标左键 |
| B | Escape |
| X / Y | F / T |
| L1 / R1（连按加速） | 屏幕背光 + / − |
| L2 / R2（按住） | Shift / Ctrl 修饰键，可与其它键组合 |
| SELECT / START | Tab / Enter（START 也用于配对确认、被拒绝时重试开遥控） |
| MODE 短按 | 立即重连 |
| MODE 长按 2 秒 | 退出程序，回到 ES 菜单 |
| 十字键 | 指针步进 |

**摇杆适配**：掌机的摇杆在不同固件上是不同的 evdev 形态。R36MAX2 上
`/dev/input/event0`（gamepad）是绝对位置轴，量程 `0..18`、中心 `9`；
`/dev/input/event6`（GPIO Joystick Mouse）是增量轴（`EV_REL`）。
注意 Linux 里 `ABS_X` 和 `REL_X` 码值都是 `0x00`，必须连命名空间一起区分，
否则同一根杆子的两路数据会互相覆盖，摇杆看起来就完全不动。
客户端的处理规则：

- 轴按 `(设备, code, 命名空间)` 分别跟踪，同一个 code 同时有 ABS/REL 两路
  时，只用事件多的那一路；
- `EV_REL` 通道报来的值若落在设备为**同一 code** 声明的 `EV_ABS` 量程内，
  判定为绝对位置轴（掌机 gamepad 就是这种形态），按
  `(值 - 中心) / 半量程` 归一化并扣掉中心死区；
- 确实越界的才当增量轴，每次上报的位移直接折算成像素。

**远程看状态**：程序在掌机上开一个 HTTP 端口（默认 8081，可用环境变量
`TDH_HTTP_PORT` 改），电脑侧直接访问：

| 路径 | 内容 |
|---|---|
| `/state` | 连接状态、遥控开关、当前摇杆轴的值与工作方式（JSON） |
| `/log` | 最近 400 行运行日志 |
| `/health` | 存活探测 |
| `/quit` | 让程序退出（方便换版本，不用在掌机上操作） |

**排错**：日志在掌机 `/ports/tdh/stdout.log`，可用 DarkOS Finder 的
`/api/read?path=/ports/tdh/stdout.log` 读取（文件较大时用
`/api/download?path=...` 拿原始字节，Finder 读大文件会报 gbk 解码错）。
常见问题：

- 屏幕一直 SEARCHING：Mac 与掌机不在同一网段，或 TwinDesk 没在运行。
- 显示「连接被拒绝 / 电脑未开启遥控开关」：电脑的 Remote 开关没开，
  掌机会自动请求打开；若一直不行，在 Mac 的 Remote 页手动打开。
- 显示「电脑鼠标在另一台设备上」：电脑的鼠标跑到另一台被控电脑上去了，
  先在电脑上切回来。
- 按键没反应：Mac 未授权辅助功能（掌机会提示需要辅助功能权限）。
- 显示 CERT CHANGED：Mac 重装过 TwinDesk，按提示重新配对即可。
- 摇杆不动：看 `/state` 里 `axes` 字段。每条形如
  `gamepad:ABS:0x00 ABS v=9 rest=9 n=0 观测 0..18 声明 0..18`，
  冒号后是**事件来自哪个命名空间**，后面是**判定出的工作方式**。
  `--` 说明量程还没判定出来（先拨一下摇杆让程序看到摆幅）；
  两路数据同时存在时 `n`（事件数）大的那路才是真正在动的。
- 连上后过十几秒自己断：电脑端 8 秒没听到消息就掐会话，掌机现在会 1 秒
  心跳 + 12 秒无响应自动重连，日志里搜「主动重连」。

## 协议要点

- 传输：TLS/WSS，TCP 47800；UDP 47801 广播发现（probe 单播回应）
- 安全：证书指纹 pinning；配对用承诺-揭示 + 6 位 SAS 码人工比对
- 遥控通道：`os:'android'` 的 `remote.*` 消息（`mm/kd/ku/md/mu/wh`）
- 开关同步：`pair.sync {feature:'remote', dir:'out', on:1}` 请求电脑打开遥控

## 许可

GPL-3.0，见 [LICENSE](LICENSE)。协议与配对流程来自
[TwinDesk](https://github.com/InukaAsith/TwinDesk)（Copyright © 2026 inukaasith），本项目为其掌机端独立实现。
