# TwinDesk 掌机端。宿主(Mac)测试用 brew 的 OpenSSL；交叉编译走 Docker（deploy/build.sh）。
CC      ?= cc
CFLAGS  ?= -std=gnu11 -O2 -Wall -Wextra
OPENSSL_CFLAGS := $(shell brew --prefix openssl 2>/dev/null)/include
OPENSSL_LIBS   := $(shell brew --prefix openssl 2>/dev/null)/lib

# 核心源文件：Task 3 起 wildcard 会自动带上 src/td_proto.c，无需改本文件。
CORE_SRC := $(wildcard src/*.c)
CORE_HDR := $(wildcard src/*.h)

# 测试清单必须从**源文件**推导，而不是从已存在的二进制推导：
#   - 用二进制推导时，全新 clone / make clean 之后列表为空，for 循环不执行，
#     `make test` 会“跑 0 个测试却退出 0”；而且新增 test/test_*.c 不会被自动构建。
#   - 从源文件推导后，Task 3 新增 test/test_proto.c 会被自动纳入并自动编译。
TEST_SRC  := $(wildcard test/test_*.c)
TEST_BINS := $(TEST_SRC:%.c=%)

test: $(TEST_BINS)
	@if [ -z "$(strip $(TEST_BINS))" ]; then \
	    echo "ERROR: no test sources found (expected test/test_*.c)" >&2; \
	    exit 1; \
	fi
	@for t in $(TEST_BINS); do echo "--- $$t ---"; ./$$t || exit 1; done

# 每个 test/test_*.c 编译成一个独立二进制，链接全部核心源文件。
test/test_%: test/test_%.c $(CORE_SRC) $(CORE_HDR)
	$(CC) $(CFLAGS) -I$(OPENSSL_CFLAGS) -o $@ $< $(CORE_SRC) -L$(OPENSSL_LIBS) -lcrypto

.PHONY: test clean
clean:
	rm -f $(TEST_BINS)
