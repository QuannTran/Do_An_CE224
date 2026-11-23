# Makefile — CE224 LVGL HMI (Native ARM64 build on Orange Pi Zero 3W)
#
# Yêu cầu gói trên Orange Pi:
#   sudo apt install -y build-essential libgpiod-dev libfreetype-dev
#
# Các mục tiêu:
#   make           : Biên dịch liblvgl.a + ce224_hmi + test_shm_layout
#   make -j8       : Biên dịch song song trên cả 8 nhân A733 (~8-12 giây)
#   make fonts     : Sinh lại 3 bộ font Tiếng Việt tĩnh từ DejaVuSans.ttf
#   make clean     : Xóa toàn bộ object file và binary
#   make distclean : Xóa cả font sinh ra

CC        := gcc
AR        := ar
TARGET    := ce224_hmi
TEST_SHM  := build/test_shm_layout

BUILD_DIR := build
LVGL_DIR  := lvgl

# Cờ nghiêm ngặt cho code dự án của chúng ta (-isystem để tránh cảnh báo từ header bên thứ 3)
APP_CFLAGS := -std=c99 -D_DEFAULT_SOURCE -DLV_CONF_INCLUDE_SIMPLE \
              -Wall -Wextra -Werror -Wconversion -Wshadow \
              -O2 -g -Iinc -Iui -isystem $(LVGL_DIR)

# Cờ cho mã nguồn bên thứ 3 (LVGL v9.2.2)
LV_CFLAGS  := -std=c99 -DLV_CONF_INCLUDE_SIMPLE -O2 -Iinc -I$(LVGL_DIR)

LDFLAGS    := -pthread -lgpiod -lrt -lm

APP_SRCS   := src/main.c \
              src/ili9341_dma.c \
              src/btn_irq.c \
              src/ipc_client.c \
              ui/ui_screens.c \
              ui/ui_font_vn_14.c \
              ui/ui_font_vn_18.c \
              ui/ui_font_vn_22.c

APP_OBJS   := $(patsubst %.c,$(BUILD_DIR)/app/%.o,$(APP_SRCS))

LV_SRCS    := $(shell find $(LVGL_DIR)/src -name '*.c')
LV_OBJS    := $(patsubst $(LVGL_DIR)/src/%.c,$(BUILD_DIR)/lvgl/%.o,$(LV_SRCS))
LV_LIB     := $(BUILD_DIR)/liblvgl.a

.PHONY: all fonts clean distclean fetch-lvgl

all: $(TARGET) $(TEST_SHM)

fetch-lvgl:
	@if [ ! -d "$(LVGL_DIR)/.git" ]; then \
		git clone --depth 1 --branch v9.2.2 https://github.com/lvgl/lvgl.git $(LVGL_DIR); \
	fi

$(BUILD_DIR)/gen_vn_font: tools/gen_vn_font.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra $$(pkg-config --cflags freetype2) $< $$(pkg-config --libs freetype2) -o $@

fonts: $(BUILD_DIR)/gen_vn_font
	./$(BUILD_DIR)/gen_vn_font /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf      14 ui_font_vn_14 ui/ui_font_vn_14.c
	./$(BUILD_DIR)/gen_vn_font /usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf 18 ui_font_vn_18 ui/ui_font_vn_18.c
	./$(BUILD_DIR)/gen_vn_font /usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf 22 ui_font_vn_22 ui/ui_font_vn_22.c

$(BUILD_DIR)/lvgl/%.o: $(LVGL_DIR)/src/%.c inc/lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(LV_CFLAGS) -c $< -o $@

$(LV_LIB): $(LV_OBJS)
	$(AR) rcs $@ $^

$(BUILD_DIR)/app/ui/ui_font_%.o: ui/ui_font_%.c inc/lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(LV_CFLAGS) -c $< -o $@

$(BUILD_DIR)/app/%.o: %.c inc/lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -c $< -o $@

$(TARGET): $(APP_OBJS) $(LV_LIB)
	$(CC) -o $@ $(APP_OBJS) $(LV_LIB) $(LDFLAGS)
	@echo ""
	@echo "✓ Build thành công: ./$(TARGET)"
	@echo ""

$(TEST_SHM): tests/test_shm_layout.c inc/ce224_ipc.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) $< -o $@

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

distclean: clean
	rm -f ui/ui_font_vn_*.c
