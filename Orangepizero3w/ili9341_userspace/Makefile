# Makefile — ILI9341 Userspace Driver (native build on Orange Pi Zero 3W)
#
# Yêu cầu: sudo apt install -y libgpiod-dev
# Build:   make
# Chạy:    sudo ./ili9341_demo --dc 139 --rst 96

CC      := gcc
TARGET  := ili9341_demo
SRCS    := main.c ili9341.c
OBJS    := $(SRCS:.c=.o)

CFLAGS  := -std=c99 -D_DEFAULT_SOURCE \
           -Wall -Wextra -Wconversion -Wshadow -Werror \
           -O2 -g
LDFLAGS := -lgpiod

.PHONY: all clean run install-deps

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	@echo ""
	@echo "✓ Build thành công: ./$(TARGET)"
	@echo "  Chạy thử: sudo ./$(TARGET) --dc 139 --rst 96"
	@echo ""

%.o: %.c ili9341.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)

install-deps:
	sudo apt update
	sudo apt install -y libgpiod-dev

run: all
	sudo ./$(TARGET)
