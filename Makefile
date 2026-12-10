# TwinDesk 掌机端。宿主(Mac)测试用 brew 的 OpenSSL；交叉编译走 Docker（deploy/build.sh）。
CC      ?= cc
CFLAGS  ?= -std=gnu11 -O2 -Wall -Wextra
OPENSSL_CFLAGS := $(shell brew --prefix openssl 2>/dev/null)/include
OPENSSL_LIBS   := $(shell brew --prefix openssl 2>/dev/null)/lib

# 注意：只列已存在的源文件。td_proto.c 在 Task 3 才出现，
# 所以下面用 wildcard 让 make 自动发现，避免 Task 1 时链接失败。
CORE_SRC := $(wildcard src/td_crypto.c src/td_json.c src/td_proto.c)

# 只有已经存在的测试二进制才进 test 目标（Task 1 还没有 test/test_proto）。
TEST_BINS := $(wildcard test/test_crypto test/test_json test/test_proto)

test: $(TEST_BINS)
	@for t in $(TEST_BINS); do echo "--- $$t ---"; ./$$t || exit 1; done

test/test_crypto: test/test_crypto.c src/td_crypto.c src/td_crypto.h
	$(CC) $(CFLAGS) -I$(OPENSSL_CFLAGS) -o $@ test/test_crypto.c src/td_crypto.c -L$(OPENSSL_LIBS) -lcrypto

test/test_json: test/test_json.c src/td_json.c src/td_json.h
	$(CC) $(CFLAGS) -o $@ test/test_json.c src/td_json.c

# td_proto.c 依赖 td_json.c 与 td_crypto.c
test/test_proto: test/test_proto.c src/td_proto.c src/td_proto.h src/td_json.c src/td_json.h src/td_crypto.c src/td_crypto.h
	$(CC) $(CFLAGS) -I$(OPENSSL_CFLAGS) -o $@ test/test_proto.c src/td_proto.c src/td_json.c src/td_crypto.c -L$(OPENSSL_LIBS) -lcrypto

.PHONY: test clean
clean:
	rm -f test/test_crypto test/test_json test/test_proto
