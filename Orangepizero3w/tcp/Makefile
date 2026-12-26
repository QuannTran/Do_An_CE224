# Makefile — CE224 v2 Edge TCP/UDP Gateway Server (C11, Zero-Alloc, Hardened)
CC       := gcc
TARGET   := ce224_tcp_server
UNIT_BIN := test_tcp_unit

CFLAGS   := -std=c11 -D_GNU_SOURCE \
            -Wall -Wextra -Werror -Wconversion -Wshadow -Wformat=2 \
            -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
            -O2 -g -I. -I../hmi_lvgl/inc
LDFLAGS  := -lrt -lm

ASAN_CFLAGS := -std=c11 -D_GNU_SOURCE \
               -Wall -Wextra -Werror -Wconversion -Wshadow \
               -fsanitize=address,undefined -fno-omit-frame-pointer \
               -O1 -g -I. -I../hmi_lvgl/inc

SRCS := server_tcp.c sensor_diag.c ce224_hmac.c
OBJS := $(SRCS:.c=.o)

.PHONY: all test asan check clean

all: $(TARGET) $(UNIT_BIN)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

%.o: %.c sensor_diag.h ce224_hmac.h jsmn.h ../hmi_lvgl/inc/ce224_ipc.h
	$(CC) $(CFLAGS) -c $< -o $@

$(UNIT_BIN): test_tcp_unit.c sensor_diag.c ce224_hmac.c jsmn.h ../hmi_lvgl/inc/ce224_ipc.h
	$(CC) $(CFLAGS) test_tcp_unit.c sensor_diag.c ce224_hmac.c -o $@ -lm

test: $(UNIT_BIN)
	./$(UNIT_BIN)

asan:
	$(CC) $(ASAN_CFLAGS) test_tcp_unit.c sensor_diag.c ce224_hmac.c -o $(UNIT_BIN)_asan -lm
	./$(UNIT_BIN)_asan
	rm -f $(UNIT_BIN)_asan

check:
	cppcheck --enable=all --inconclusive --std=c11 --error-exitcode=1 \
		--suppress=missingIncludeSystem --suppress=unusedFunction \
		-I. -I../hmi_lvgl/inc server_tcp.c sensor_diag.c ce224_hmac.c test_tcp_unit.c

clean:
	rm -f $(OBJS) $(TARGET) $(UNIT_BIN) $(UNIT_BIN)_asan
