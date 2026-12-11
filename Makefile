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
TEST_DEPS_keys   := src/td_keys.c
TEST_DEPS_axis   := src/td_axis.c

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

# 端到端联调客户端（Task 4）。不参与 make test，由 tools/integration_test.js 调用。
tools/it_client: tools/it_client.c src/td_ws.c src/td_proto.c src/td_json.c src/td_crypto.c $(CORE_HDR)
	$(CC) $(CFLAGS) -I$(OPENSSL_CFLAGS) -o $@ tools/it_client.c src/td_ws.c src/td_proto.c src/td_json.c src/td_crypto.c -L$(OPENSSL_LIBS) -lssl -lcrypto

# clean 要删掉 test/test_* 下的**所有**构建产物，包括源文件被删掉后
# 残留在 test/ 里的陈旧二进制；但必须保留源文件(.c/.h)和向量文件(.json)。
TEST_ARTIFACTS := $(filter-out %.c %.h %.json,$(wildcard test/test_*))

clean:
	rm -f $(sort $(TEST_BINS) $(TEST_ARTIFACTS) tools/it_client)
