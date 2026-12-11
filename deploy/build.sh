#!/usr/bin/env bash
# 交叉编译掌机端 tdh（arm64 Linux）。需要 Docker 和 jooanview-base:arm64 镜像
# （Ubuntu 20.04 / glibc 2.31 / SDL2 2.0.10，与 R36MAX2 的 EmuELEC 用户态一致）。
set -euo pipefail
cd "$(dirname "$0")/.."

docker run --rm --platform linux/arm64 -v "$PWD":/src -w /src jooanview-base:arm64 bash -c '
  set -e
  dpkg --configure -a
  apt-get update -qq
  apt-get install -y --no-install-recommends libssl-dev >/dev/null
  gcc -std=gnu11 -O2 -Wall -Wextra \
      -o /src/deploy/tdh \
      src/td_main.c src/td_proto.c src/td_json.c src/td_crypto.c \
      src/td_ws.c src/td_input.c src/td_ui.c src/td_keys.c src/td_font.c \
      src/td_log.c src/td_http.c src/td_axis.c \
      -lSDL2 -lm \
      -Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic -lpthread -ldl
'
ls -l deploy/tdh
file deploy/tdh 2>/dev/null || true
