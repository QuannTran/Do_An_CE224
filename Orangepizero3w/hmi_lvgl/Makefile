# Makefile — CE224 v2 LVGL HMI (C11, Hardened, Zero Dynamic Allocation)
#
# Yêu cầu gói trên Orange Pi:
#   sudo apt install -y build-essential libgpiod-dev libfreetype-dev cppcheck
#
# Các mục tiêu:
#   make           : Biên dịch liblvgl.a + ce224_hmi + build/test_shm_layout
#   make -j8       : Biên dịch song song trên cả 8 nhân A733
#   make fetch-lvgl: Tải đúng tag v9.2.2 của LVGL (không commit lvgl/ vào Git)
#   make fonts     : Sinh lại 3 bộ font Tiếng Việt tĩnh từ DejaVuSans.ttf
#   make check     : Chạy phân tích tĩnh cppcheck
#   make asan      : Kiểm thử ABI/CRC dưới AddressSanitizer + UBSan
#   make clean     : Xóa toàn bộ object file và binary

CC        := gcc
AR        := ar
TARGET    := ce224_hmi
TEST_SHM  := build/test_shm_layout

BUILD_DIR := build
LVGL_DIR  := lvgl

APP_CFLAGS := -std=c11 -D_GNU_SOURCE -DLV_CONF_INCLUDE_SIMPLE \
              -Wall -Wextra -Werror -Wconversion -Wshadow \
              -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
              -O2 -g -Iinc -Iui -isystem $(LVGL_DIR)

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

LV_SRCS    := $(shell find $(LVGL_DIR)/src -name '*.c' 2>/dev/null)
LV_OBJS    := $(patsubst $(LVGL_DIR)/src/%.c,$(BUILD_DIR)/lvgl/%.o,$(LV_SRCS))
LV_LIB     := $(BUILD_DIR)/liblvgl.a

.PHONY: all fonts check asan clean distclean fetch-lvgl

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

$(BUILD_DIR)/app/%.o: %.c inc/lv_conf.h inc/ce224_ipc.h
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -c $< -o $@

$(TARGET): $(APP_OBJS) $(LV_LIB)
	$(CC) -o $@ $(APP_OBJS) $(LV_LIB) $(LDFLAGS)
	@echo ""
	@echo "✓ Build thành công: ./$(TARGET)"
	@echo ""

$(TEST_SHM): tests/test_shm_layout.c inc/ce224_ipc.h
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wconversion -Wshadow -O2 -Iinc $< -o $@

check:
	cppcheck --enable=all --inconclusive --std=c11 --error-exitcode=1 \
		--suppress=missingIncludeSystem --suppress=unusedFunction \
		-Iinc -Iui src/main.c src/ili9341_dma.c src/btn_irq.c src/ipc_client.c ui/ui_screens.c tests/test_shm_layout.c

asan:
	@mkdir -p $(BUILD_DIR)
	$(CC) -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wconversion -Wshadow \
		-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g \
		-Iinc tests/test_shm_layout.c -o $(BUILD_DIR)/test_shm_layout_asan
	./$(BUILD_DIR)/test_shm_layout_asan
	rm -f $(BUILD_DIR)/test_shm_layout_asan

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

distclean: clean
	rm -f ui/ui_font_vn_*.c
