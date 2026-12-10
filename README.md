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
| 交叉编译与掌机部署 | 🚧 计划中 |

协议核心已与真实 Mac 端（TwinDesk 桌面版）联调通过，并用 TLS 假主机做了全链路回归。

## 构建与测试

依赖：OpenSSL 开发库、GNU Make、Node.js（仅联调工具需要）。

```sh
make test                      # 单元测试（crypto / json / proto，89 断言）
node tools/integration_test.js # 端到端：TLS 假主机 + 真 C 客户端，12 项检查
```

端到端覆盖：`pair.start → pair.nonce → pair.reveal → SAS 交叉核对 → pair.confirm
→ pair.ok → hello → welcome → remote.hello → remote.state → remote.* 遥控消息 → ping/pong`。

## 目录结构

```
src/    td_crypto  td_json  td_ws  td_proto
test/   单元测试 + 黄金向量（由官方实现生成）
tools/  mock_host.js（TLS 假主机） it_client.c（联调客户端） integration_test.js
docs/   设计与实现计划
```

## 协议要点

- 传输：TLS/WSS，TCP 47800；UDP 47801 广播发现（probe 单播回应）
- 安全：证书指纹 pinning；配对用承诺-揭示 + 6 位 SAS 码人工比对
- 遥控通道：`os:'android'` 的 `remote.*` 消息（`mm/kd/ku/md/mu/wh`）

## 许可

GPL-3.0，见 [LICENSE](LICENSE)。协议与配对流程来自
[TwinDesk](https://github.com/InukaAsith/TwinDesk)（Copyright © 2026 inukaasith），本项目为其掌机端独立实现。
