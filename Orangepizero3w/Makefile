# Top-Level SSOT Makefile — CE224 v2 Orange Pi Zero 3W
#
# Các mục tiêu chính:
#   make all          : Biên dịch toàn bộ ce224_tcp_server + ce224_hmi + test binaries
#   make check        : Chạy phân tích tĩnh (cppcheck C11 + python py_compile)
#   make asan         : Chạy unit test C11 dưới AddressSanitizer + UBSan
#   make test         : Chạy unit test C11 + kiểm thử Python (không cần phần cứng LCD)
#   make dts          : Biên dịch 3 Device Tree Overlays (.dtbo)
#   make deploy       : Deploy 1 lệnh lên board qua rsync + build + smoke test + auto-rollback
#   make install-board: Chạy provisioning user ce224, udev, tmpfiles, systemd trên board

BOARD ?= orangepi@10.74.9.1

.PHONY: all tcp hmi demo dts check asan test deploy install-board clean

all: tcp hmi

tcp:
	$(MAKE) -C tcp all

hmi:
	$(MAKE) -C hmi_lvgl fetch-lvgl
	$(MAKE) -C hmi_lvgl all

demo:
	$(MAKE) -C ili9341_demo all

dts:
	$(MAKE) -C dts all

check:
	$(MAKE) -C tcp check
	$(MAKE) -C hmi_lvgl check
	python3 -m py_compile Database_manager.py test_ce224_hmi.py test_team_integration.py manual_verify_after_reboot.py web_flask/config.py web_flask/ipc_bridge.py web_flask/db_repo.py web_flask/app.py web_flask/run_server.py web_flask/tests/test_web_flask.py

asan:
	$(MAKE) -C tcp asan
	$(MAKE) -C hmi_lvgl asan

test:
	$(MAKE) -C tcp test
	$(MAKE) -C hmi_lvgl build/test_shm_layout
	./hmi_lvgl/build/test_shm_layout
	python3 -m unittest discover -s web_flask/tests -v

deploy:
	bash deploy/deploy_board.sh $(BOARD)

install-board:
	ssh $(BOARD) "sudo bash /opt/ce224/deploy/install_board.sh"

clean:
	$(MAKE) -C tcp clean
	$(MAKE) -C hmi_lvgl clean
	$(MAKE) -C ili9341_demo clean
	$(MAKE) -C dts clean
