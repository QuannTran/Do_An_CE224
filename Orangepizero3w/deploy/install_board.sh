#!/usr/bin/env bash
# ==============================================================================
# FILE: install_board.sh
# MỤC ĐÍCH: Script cấp phát hạ tầng (Provisioning) chạy 1 lần trên Orange Pi Zero 3W
#           để thiết lập hoàn chỉnh môi trường sản xuất chuẩn bảo mật cho CE224 v2.
#
# ĐẶC TÍNH THIẾT KẾ — IDEMPOTENT (Lũy đẳng / An toàn khi chạy lại nhiều lần):
#   - Mọi bước tạo user/group, tạo khóa `psk.key`, tạo `ce224.env` hay di trú DB
#     đều kiểm tra tồn tại trước khi làm -> chạy lại script sẽ KHÔNG ghi đè khóa
#     bí mật hay làm mất dữ liệu lịch sử đang có.
#
# TÓM TẮT 7 GIAI ĐOẠN PROVISIONING:
#   [1/7] Tạo user/group hệ thống không đặc quyền `ce224` và các nhóm phần cứng.
#   [2/7] Cài toolchain biên dịch C, thư viện GPIO/FreeType, Python/Flask/Waitress,
#         công cụ phân tích tĩnh (cppcheck), trình dịch DTS (dtc) và giữ đồng hồ.
#   [3/7] Cấu hình múi giờ Việt Nam (UTC+7), đồng bộ NTP và `fake-hwclock`.
#   [4/7] Khởi tạo cây thư mục chuẩn FHS và di trú an toàn SQLite DB cũ (nếu có).
#   [5/7] Sinh khóa HMAC-SHA256 ngẫu nhiên 256-bit (`psk.key`) và `ce224.env`.
#   [6/7] Cài đặt udev rules (quyền SPI/GPIO/Input) và cấu hình `tmpfiles.d`.
#   [7/7] Cài đặt & kích hoạt tự chạy lúc boot cho 4 systemd service hardened.
#
# CÁCH CHẠY TRÊN BOARD:
#   sudo bash /opt/ce224/deploy/install_board.sh
# ==============================================================================

# install_board.sh — Provisioning 1 lần (idempotent) cho Orange Pi Zero 3W
# Chạy trên board: sudo bash /opt/ce224/deploy/install_board.sh

# Chế độ thực thi nghiêm ngặt cho Bash (Unofficial Bash Strict Mode):
#   - `-e` (errexit) : Dừng ngay lập tức nếu bất kỳ lệnh nào trả về mã lỗi != 0
#   - `-u` (nounset) : Báo lỗi nếu tham chiếu tới biến chưa được khai báo (tránh gõ nhầm)
#   - `-o pipefail`  : Trong chuỗi pipe `cmd1 | cmd2`, nếu `cmd1` lỗi thì cả chuỗi báo lỗi
set -euo pipefail

# Định nghĩa 3 thư mục cốt lõi theo chuẩn cấu trúc thư mục Linux (FHS):
#   - APP_DIR  : Chứa mã nguồn, file nhị phân thực thi và tài nguyên tĩnh (chỉ đọc lúc chạy)
#   - STATE_DIR: Chứa dữ liệu trạng thái bền vững trên thẻ nhớ (SQLite sensor_data.db)
#   - ETC_DIR  : Chứa file cấu hình và khóa bí mật HMAC (thuộc sở hữu root:ce224)
APP_DIR="/opt/ce224"
STATE_DIR="/var/lib/ce224"
ETC_DIR="/etc/ce224"

# ------------------------------------------------------------------------------
# BƯỚC 1/7: Tạo tài khoản dịch vụ không đặc quyền `ce224` & các nhóm phần cứng
# ------------------------------------------------------------------------------
echo "=== [1/7] Tạo user/group không đặc quyền 'ce224' & nhóm phần cứng ==="
# Kiểm tra từng nhóm bằng `getent group`; nếu chưa tồn tại thì tạo nhóm hệ thống
# (`--system` dùng GID < 1000) phục vụ phân quyền thiết bị SPI, GPIO, Input và CE224
getent group spi >/dev/null || groupadd --system spi
getent group gpio >/dev/null || groupadd --system gpio
getent group input >/dev/null || groupadd --system input
getent group ce224 >/dev/null || groupadd --system ce224

# Kiểm tra tài khoản `ce224` đã tồn tại chưa (`id -u` trả về lỗi nếu chưa có).
# Nếu chưa có, tạo tài khoản hệ thống tối thiểu để chạy 4 service thay cho `root`:
#   - `--system`             : tài khoản dịch vụ hệ thống (UID < 1000, không hết hạn mật khẩu)
#   - `--gid ce224`          : nhóm chính là `ce224`
#   - `--groups spi,gpio,input`: tham gia 3 nhóm phụ để mở phần cứng màn hình & nút nhấn
#   - `--home-dir /nonexistent`: không tạo thư mục `/home/ce224`
#   - `--shell /usr/sbin/nologin`: cấm đăng nhập tương tác qua SSH hoặc console TTY
if ! id -u ce224 >/dev/null 2>&1; then
    useradd --system --gid ce224 --groups spi,gpio,input \
        --home-dir /nonexistent --shell /usr/sbin/nologin ce224
fi

# Thêm user orangepi vào nhóm ce224 để thao tác debug/Web Flask không cần root
# Lưu ý: cờ `-aG` (append Groups) rất quan trọng — thiếu `-a` sẽ ghi đè mất nhóm `sudo`!
# Dùng `|| true` để không dừng script nếu lệnh trả về mã phụ không nghiêm trọng.
if id -u orangepi >/dev/null 2>&1; then
    usermod -aG ce224 orangepi || true
fi

# ------------------------------------------------------------------------------
# BƯỚC 2/7: Cài đặt công cụ biên dịch, thư viện hệ thống, phân tích tĩnh & giữ giờ
# ------------------------------------------------------------------------------
echo "=== [2/7] Cài đặt gói build, phân tích tĩnh & giữ đồng hồ khi mất NTP ==="
# Cập nhật danh sách gói apt từ kho Debian/Armbian ở chế độ yên lặng (`-qq`)
apt-get update -qq

# Cài đặt toàn bộ gói cần thiết không cần tương tác người dùng (`DEBIAN_FRONTEND=noninteractive`
# ngăn các hộp thoại ncurses làm treo script tự động):
#   - `build-essential`      : trình biên dịch GCC, G++, GNU Make và thư viện chuẩn C
#   - `git`, `rsync`         : tải thư viện LVGL và đồng bộ mã nguồn triển khai CI/CD
#   - `libgpiod-dev`         : header & thư viện C đọc/ghi GPIO chuẩn `/dev/gpiochip*`
#   - `libfreetype-dev`      : thư viện render font chữ TrueType (nếu hiển thị font nâng cao)
#   - `pkg-config`           : tự động tìm cờ biên dịch/liên kết thư viện cho Makefile
#   - `sqlite3`              : công cụ dòng lệnh bảo trì và checkpoint cơ sở dữ liệu
#   - `python3`, `python3-flask`, `python3-waitress`: runtime Python & Web WSGI production
#   - `cppcheck`             : công cụ phân tích tĩnh (Static Analysis) bắt lỗi mã C
#   - `device-tree-compiler` : cung cấp lệnh `dtc` biên dịch các file `.dts` -> `.dtbo`
#   - `fake-hwclock`         : lưu giờ định kỳ xuống đĩa & khôi phục lúc boot khi mất mạng/không có RTC
#   - `systemd-timesyncd`    : dịch vụ đồng bộ thời gian mạng SNTP gọn nhẹ của systemd
DEBIAN_FRONTEND=noninteractive apt-get install -y \
    build-essential git rsync libgpiod-dev libfreetype-dev pkg-config \
    sqlite3 python3 python3-flask python3-waitress cppcheck device-tree-compiler fake-hwclock systemd-timesyncd

# ------------------------------------------------------------------------------
# BƯỚC 3/7: Thiết lập múi giờ địa phương & kích hoạt các dịch vụ giữ thời gian
# ------------------------------------------------------------------------------
echo "=== [3/7] Cấu hình múi giờ Asia/Ho_Chi_Minh & đồng bộ NTP + fake-hwclock ==="
# Đặt múi giờ Việt Nam (UTC+7) để lịch tưới và trục giờ biểu đồ hiển thị đúng giờ địa phương
timedatectl set-timezone Asia/Ho_Chi_Minh || true
# Bật tự chạy lúc boot VÀ khởi động ngay lập tức (`--now`) cho NTP + fake-hwclock
systemctl enable --now systemd-timesyncd fake-hwclock || true

# ------------------------------------------------------------------------------
# BƯỚC 4/7: Khởi tạo cấu trúc thư mục FHS & di trú dữ liệu SQLite cũ (nếu có)
# ------------------------------------------------------------------------------
echo "=== [4/7] Tạo thư mục chuẩn FHS (/opt/ce224, /var/lib/ce224, /etc/ce224) ==="
# Tạo đầy đủ các thư mục (tạo cả thư mục cha nếu thiếu với `-p`, không báo lỗi nếu đã tồn tại)
mkdir -p "${APP_DIR}" "${STATE_DIR}" "${ETC_DIR}" /run/ce224
# Giao quyền sở hữu mã nguồn và cấu hình cho `root:ce224` (chỉ root được sửa, nhóm ce224 đọc)
chown -R root:ce224 "${APP_DIR}" "${ETC_DIR}"
# Khóa quyền `/etc/ce224` ở `0750` (rwxr-x---) ngăn người dùng khác xem danh sách file bí mật
chmod 0750 "${ETC_DIR}"
# Giao quyền sở hữu thư mục DB bền vững và thư mục RAM runtime cho `ce224:ce224`
chown -R ce224:ce224 "${STATE_DIR}" /run/ce224
# Đặt quyền `0750` cho cả 2 thư mục dữ liệu để cách ly khỏi người dùng khác trên hệ thống
chmod 0750 "${STATE_DIR}" /run/ce224

# Di trú DB cũ từ /home/orangepi/ce224_hmi/db/ nếu có
# Chỉ thực hiện khi vị trí mới chưa có DB VÀ vị trí cũ có tồn tại (bảo đảm idempotent,
# tuyệt đối không ghi đè mất dữ liệu mới ở `/var/lib/ce224/sensor_data.db`).
if [ ! -f "${STATE_DIR}/sensor_data.db" ] && [ -f "/home/orangepi/ce224_hmi/db/sensor_data.db" ]; then
    echo ">>> Di trú sensor_data.db cũ sang ${STATE_DIR}/"
    # CỰC KỲ QUAN TRỌNG VỚI SQLITE WAL: ép dồn toàn bộ giao dịch đang nằm trong file
    # `-wal` vào file `.db` chính rồi cắt file `-wal` về 0 byte TRƯỚC KHI copy để
    # đảm bảo không bị mất các bản ghi gần nhất!
    sqlite3 /home/orangepi/ce224_hmi/db/sensor_data.db "PRAGMA wal_checkpoint(TRUNCATE);" || true
    # Sao chép file DB đã được checkpoint sạch sang vị trí chuẩn FHS
    cp /home/orangepi/ce224_hmi/db/sensor_data.db "${STATE_DIR}/sensor_data.db"
    # Gán chủ sở hữu `ce224:ce224` để `ce224-db.service` đọc/ghi được
    chown ce224:ce224 "${STATE_DIR}/sensor_data.db"
    # Đặt quyền `0640` (rw-r-----): chủ `ce224` đọc/ghi, nhóm `ce224` đọc, người ngoài bị chặn
    chmod 0640 "${STATE_DIR}/sensor_data.db"
fi

# ------------------------------------------------------------------------------
# BƯỚC 5/7: Sinh khóa bí mật HMAC-SHA256 PSK & tạo file cấu hình môi trường
# ------------------------------------------------------------------------------
echo "=== [5/7] Sinh khóa HMAC-SHA256 PSK (0640) & file cấu hình /etc/ce224/ce224.env ==="
# Chỉ sinh khóa mới khi `/etc/ce224/psk.key` chưa tồn tại (không làm hỏng kết nối với
# các node ESP32 đã được nạp khóa cũ)
if [ ! -f "${ETC_DIR}/psk.key" ]; then
    # Tạo khóa bí mật 256-bit chất lượng mật mã:
    #   - `head -c 32 /dev/urandom`: rút 32 byte ngẫu nhiên (256 bit entropy) từ CSPRNG kernel
    #   - `od -An -tx1`            : chuyển 32 byte sang hệ thập lục phân (64 ký tự hex),
    #                                `-An` bỏ cột địa chỉ offset
    #   - `tr -d ' \n'`            : xóa khoảng trắng và dấu xuống dòng thành 1 chuỗi hex liền
    head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "${ETC_DIR}/psk.key"
    # Bổ sung đúng 1 ký tự xuống dòng cuối file theo chuẩn văn bản POSIX
    echo "" >> "${ETC_DIR}/psk.key"
    # Chủ `root` sở hữu (không ai ngoài root sửa được khóa), nhóm `ce224` được phép đọc
    chown root:ce224 "${ETC_DIR}/psk.key"
    # Quyền chặt `0640` (rw-r-----): người dùng khác hoàn toàn không đọc trộm được PSK
    chmod 0640 "${ETC_DIR}/psk.key"
fi

# Tạo file biến môi trường mặc định `/etc/ce224/ce224.env` nếu chưa tồn tại.
# Dùng heredoc có dấu nháy đơn `<< 'EOF'` để giữ nguyên văn nội dung (không mở rộng biến `$`).
# Biến `CE224_AUTH_MODE` điều khiển chính sách xác thực HMAC của `ce224-tcp.service`:
#   - `compat`: kiểm tra chữ ký nếu gói tin có trường `"hmac"`, nhưng vẫn cho phép node
#               ESP32 cũ chưa gắn chữ ký hoạt động trong giai đoạn chuyển tiếp.
#   - `strict`: bắt buộc mọi gói TCP từ ESP32 đều phải có chữ ký HMAC-SHA256 hợp lệ.
if [ ! -f "${ETC_DIR}/ce224.env" ]; then
    cat > "${ETC_DIR}/ce224.env" << 'EOF'
# compat: xác thực khi có "hmac", vẫn tương thích ESP32 chưa gắn chữ ký
# strict: bắt buộc mọi gói TCP ESP32 phải có HMAC-SHA256 hợp lệ
CE224_AUTH_MODE=compat
EOF
    # Gán chủ `root:ce224` và quyền `0640` (service đọc được qua EnvironmentFile=, không tự sửa được)
    chown root:ce224 "${ETC_DIR}/ce224.env"
    chmod 0640 "${ETC_DIR}/ce224.env"
fi

# ------------------------------------------------------------------------------
# BƯỚC 6/7: Cài đặt quy tắc phần cứng udev và cấu hình thư mục boot tmpfiles.d
# ------------------------------------------------------------------------------
echo "=== [6/7] Cài đặt udev rules & tmpfiles.d ==="
# Dùng `install -m 0644` để sao chép nguyên tử kèm áp đặt quyền chuẩn `rw-r--r--`
install -m 0644 "${APP_DIR}/deploy/99-ce224.rules" /etc/udev/rules.d/99-ce224.rules
install -m 0644 "${APP_DIR}/deploy/ce224-tmpfiles.conf" /etc/tmpfiles.d/ce224.conf
# Báo daemon `systemd-udevd` nạp lại toàn bộ quy tắc mới từ `/etc/udev/rules.d/`
udevadm control --reload-rules
# Kích hoạt lại sự kiện phần cứng cho đúng 3 phân hệ SPI, GPIO, Input để phân quyền
# `GROUP="ce224"` và symlink `/dev/input/ce224-keys` có hiệu lực NGAY không cần reboot
udevadm trigger --subsystem-match=spidev --subsystem-match=gpio --subsystem-match=input || true
# Thực thi ngay cấu hình `tmpfiles.d` để tạo/đồng bộ quyền cho 3 thư mục CE224
systemd-tmpfiles --create /etc/tmpfiles.d/ce224.conf

# ------------------------------------------------------------------------------
# BƯỚC 7/7: Cài đặt 4 unit systemd đã tăng cường bảo mật (CIS Hardened)
# ------------------------------------------------------------------------------
echo "=== [7/7] Cài đặt 4 systemd service hardened ==="
# Cài 4 file `.service` vào `/etc/systemd/system/` với quyền chuẩn `0644`
install -m 0644 "${APP_DIR}/systemd/ce224-tcp.service" /etc/systemd/system/ce224-tcp.service
install -m 0644 "${APP_DIR}/systemd/ce224-db.service"  /etc/systemd/system/ce224-db.service
install -m 0644 "${APP_DIR}/systemd/ce224-hmi.service" /etc/systemd/system/ce224-hmi.service
install -m 0644 "${APP_DIR}/systemd/ce224-web.service" /etc/systemd/system/ce224-web.service
# Bắt buộc nạp lại cấu hình systemd sau khi thêm hoặc sửa bất kỳ file unit nào
systemctl daemon-reload
# Đăng ký cả 4 service tự động khởi chạy cùng hệ thống khi board bật nguồn
# (tạo symlink trong `/etc/systemd/system/multi-user.target.wants/`)
systemctl enable ce224-tcp.service ce224-db.service ce224-hmi.service ce224-web.service

echo "=== HOÀN TẤT PROVISIONING ORANGE PI ZERO 3W ==="
