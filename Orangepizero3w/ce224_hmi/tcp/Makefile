# Makefile — CE224 Edge TCP/UDP Gateway Server (Orange Pi Zero 3W ARM64)
CC      := gcc
TARGET  := ce224_tcp_server
CFLAGS  := -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -Wconversion -Wshadow -O2 -g -I. -I../inc -I../hmi_lvgl/inc
LDFLAGS := -lrt

SRCS := server_tcp.c logic_control.c irrigation_control.c
OBJS := $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

%.o: %.c irrigation_control.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
