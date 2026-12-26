#!/usr/bin/env bash
# ==============================================================================
# FILE: deploy_board.sh
# MỤC ĐÍCH: Pipeline triển khai tự động (CD — Continuous Deployment) chạy từ máy
#           phát triển (Host PC / Linux / WSL) đẩy mã nguồn lên Orange Pi Zero 3W
#           qua SSH + rsync, tích hợp Backup nhị phân, biên dịch native ARM64,
#           kiểm thử tự động (Unit Test + ABI SHM + IPC Smoke Test) và Auto-Rollback.
#
# QUY TRÌNH 4 GIAI ĐOẠN (Atomic-style Deployment):
#   [CD 1/4] Đồng bộ mã nguồn SSOT (Single Source of Truth) từ máy Host lên thư mục
#            đệm `/tmp/ce224_stage` trên board (loại trừ file nhị phân x86, DB, key).
#   [CD 2/4] Qua SSH trên board: sao lưu binary đang chạy vào `/tmp/ce224_rollback`,
#            chép code mới vào `/opt/ce224`, biên dịch đa nhân ARM64 cho TCP & HMI,
#            chạy unit test C (`make test`) & kiểm tra layout struct SHM, cập nhật unit.
#   [CD 3/4] Khởi động lại 4 dịch vụ systemd theo đúng thứ tự phụ thuộc
#            (`ce224-tcp` trước -> chờ 1s -> `ce224-db`, `ce224-hmi`, `ce224-web`).
#   [CD 4/4] Kiểm thử khói (Post-Deploy Smoke Test):
#            + Kiểm tra cả 4 service ở trạng thái `active`; nếu bất kỳ service nào
#              sập -> TỰ ĐỘNG ROLLBACK khôi phục binary cũ và thoát mã lỗi 1!
#            + Kết nối trực tiếp Unix Domain Socket `ctrl.sock` và `db.sock` gửi
#              lệnh PING xác nhận giao tiếp IPC thực tế trả về `"status": "ok"`.
#
# CÁCH DÙNG TỪ MÁY PHÁT TRIỂN:
#   bash deploy/deploy_board.sh orangepi@10.74.9.1
#   (nếu bỏ trống tham số sẽ dùng mặc định orangepi@10.74.9.1)
# ==============================================================================

# deploy_board.sh — Triển khai CI/CD tự động lên Orange Pi Zero 3W (Atomic Backup + Smoke Test + Rollback)
# Cách dùng:
#   bash deploy/deploy_board.sh orangepi@10.74.9.1

# Bật chế độ nghiêm ngặt Bash: dừng ngay khi có lệnh lỗi (`-e`), cấm biến chưa khai báo
# (`-u`), và bắt lỗi ở mọi công đoạn trong chuỗi pipe (`-o pipefail`)
set -euo pipefail

# Địa chỉ SSH của board đích: lấy từ tham số dòng lệnh đầu tiên (`$1`); nếu người dùng
# không truyền thì sử dụng giá trị mặc định `orangepi@10.74.9.1`
BOARD="${1:-orangepi@10.74.9.1}"
# Thư mục đệm (staging) trên RAM/tmp của board để nhận code từ rsync trước khi chép vào
# `/opt/ce224` — tránh tình trạng rớt mạng giữa chừng làm hỏng bản đang chạy
REMOTE_STAGE="/tmp/ce224_stage"
# Thư mục ứng dụng sản xuất chính thức trên board (chuẩn FHS)
REMOTE_APP="/opt/ce224"
# Xác định đường dẫn tuyệt đối của thư mục gốc dự án (cha của thư mục `deploy/`)
# dựa trên vị trí file script hiện tại, đảm bảo chạy đúng bất kể đang đứng ở thư mục nào
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# ------------------------------------------------------------------------------
# GIAI ĐOẠN CD 1/4: Đồng bộ mã nguồn SSOT từ máy Host lên vùng đệm trên board
# ------------------------------------------------------------------------------
echo "=== [CD 1/4] Đồng bộ mã nguồn SSOT lên ${BOARD}:${REMOTE_STAGE} (rsync) ==="
# Giải thích các cờ `rsync`:
#   - `-a` (archive): đồng bộ đệ quy, giữ nguyên quyền, symlink và thời gian sửa đổi
#   - `-v` (verbose): in danh sách file được truyền để dễ theo dõi tiến độ
#   - `-z` (compress): nén dữ liệu trên đường truyền mạng SSH để tăng tốc
#   - `--delete`: xóa các file thừa trên đích không còn tồn tại trong mã nguồn SSOT
# Giải thích các mẫu loại trừ (`--exclude`):
#   - `build/`, `*.o`, `*.a`, `ce224_hmi`, `ce224_tcp_server`, `test_tcp_unit`:
#     không đẩy file biên dịch trung gian hoặc binary kiến trúc x86_64 lên board ARM64
#   - `lvgl/`: thư viện đồ họa LVGL rất lớn, đã clone sẵn trên board nên bỏ qua khi sync
#   - `*.db*`, `*.key`: BẢO VỆ DỮ LIỆU & BẢO MẬT — tuyệt đối không ghi đè DB và khóa PSK
#   - `__pycache__/`: bỏ qua bytecode Python tạm sinh ra trên máy phát triển
rsync -avz --delete \
    --exclude 'build/' \
    --exclude 'lvgl/' \
    --exclude '*.o' \
    --exclude '*.a' \
    --exclude '*.db*' \
    --exclude '*.key' \
    --exclude '__pycache__/' \
    --exclude 'ce224_hmi' \
    --exclude 'ce224_tcp_server' \
    --exclude 'test_tcp_unit' \
    "${SCRIPT_DIR}/" "${BOARD}:${REMOTE_STAGE}/"

# ------------------------------------------------------------------------------
# GIAI ĐOẠN CD 2/4..4/4: Thực thi toàn bộ quy trình Backup, Build, Restart & Smoke Test
# trực tiếp trên Orange Pi Zero 3W trong MỘT phiên SSH duy nhất (tiết kiệm bắt tay SSH)
# ------------------------------------------------------------------------------
echo "=== [CD 2/4] Backup binary cũ, đồng bộ vào ${REMOTE_APP} và biên dịch ARM64 ==="
# Tham số SSH quan trọng:
#   - `-o StrictHostKeyChecking=accept-new`: tự động chấp nhận khóa máy chủ (host key)
#     ở lần kết nối đầu tiên (TOFU), nhưng vẫn chặn kết nối báo lỗi nếu khóa bị thay đổi
#     bất thường (chống tấn công giả mạo MITM)
#   - `bash -s`: yêu cầu shell Bash trên board đọc kịch bản lệnh từ luồng stdin
#   - `<< 'REMOTE_EOF'`: heredoc CÓ DẤU NHÁY ĐƠN giúp toàn bộ biến `${REMOTE_APP}`,
#     `$(nproc)` được giữ nguyên và đánh giá TẠI BOARD chứ không bị máy Host mở rộng trước!
ssh -o StrictHostKeyChecking=accept-new "${BOARD}" bash -s << 'REMOTE_EOF'
# Bật chế độ thực thi nghiêm ngặt trên phiên shell từ xa của board
set -euo pipefail
# Khai báo lại các đường dẫn làm việc trên board đích
REMOTE_STAGE="/tmp/ce224_stage"
REMOTE_APP="/opt/ce224"
# Thư mục lưu bản sao lưu nhị phân đang hoạt động tốt để phục vụ Auto-Rollback khi lỗi
BACKUP_DIR="/tmp/ce224_rollback"

# Đảm bảo thư mục ứng dụng và thư mục sao lưu đã tồn tại
sudo mkdir -p "${REMOTE_APP}" "${BACKUP_DIR}"
# Sao lưu file nhị phân Gateway TCP đang chạy (nếu đã có từ lần triển khai trước)
if [ -f "${REMOTE_APP}/tcp/ce224_tcp_server" ]; then
    sudo cp "${REMOTE_APP}/tcp/ce224_tcp_server" "${BACKUP_DIR}/ce224_tcp_server"
fi
# Sao lưu file nhị phân HMI LVGL đang chạy (nếu đã có từ lần triển khai trước)
if [ -f "${REMOTE_APP}/hmi_lvgl/ce224_hmi" ]; then
    sudo cp "${REMOTE_APP}/hmi_lvgl/ce224_hmi" "${BACKUP_DIR}/ce224_hmi"
fi

# Đồng bộ code mới, giữ lại lvgl/ đã clone để build nhanh
# Đồng thời loại trừ `hmi_lvgl/build/` để GNU Make tận dụng incremental build (chỉ biên dịch
# lại file nguồn thay đổi thay vì biên dịch lại toàn bộ thư viện LVGL mất nhiều phút)
sudo rsync -a --delete \
    --exclude 'hmi_lvgl/lvgl/' \
    --exclude 'hmi_lvgl/build/' \
    "${REMOTE_STAGE}/" "${REMOTE_APP}/"

# Chuyển vào thư mục ứng dụng chính thức để tiến hành biên dịch native trên CPU ARM64
cd "${REMOTE_APP}"
# Đảm bảo mã nguồn thư viện LVGL đúng phiên bản đã được tải sẵn (idempotent nếu đã có)
sudo make -C hmi_lvgl fetch-lvgl
# Biên dịch sạch toàn bộ Gateway TCP tận dụng toàn bộ số nhân CPU (`-j$(nproc)`) và chạy
# bộ Unit Test C (`test`). Nếu biên dịch hoặc unit test thất bại, `set -e` dừng ngay tại đây
# TRƯỚC KHI đụng tới các service đang phục vụ!
sudo make -C tcp clean && sudo make -C tcp -j"$(nproc)" all test
# Biên dịch đa nhân cho ứng dụng HMI LVGL và công cụ kiểm tra bố cục bộ nhớ chia sẻ
sudo make -C hmi_lvgl -j"$(nproc)" all
# Kiểm chứng đối khớp kích thước & offset các trường trong struct POSIX Shared Memory
# giữa tầng TCP và tầng HMI — ngăn lỗi lệch ABI/struct padding gây đọc sai cảm biến
sudo ./hmi_lvgl/build/test_shm_layout

# Khôi phục chủ sở hữu chuẩn `root:ce224` sau khi build bằng `sudo` để user `ce224`
# đọc và thực thi được các binary/script mới nhất
sudo chown -R root:ce224 "${REMOTE_APP}" || true
# Cập nhật mới nhất cả 4 file unit systemd (quyền chuẩn `0644`) vào `/etc/systemd/system/`
sudo install -m 0644 "${REMOTE_APP}/systemd/ce224-tcp.service" /etc/systemd/system/
sudo install -m 0644 "${REMOTE_APP}/systemd/ce224-db.service"  /etc/systemd/system/
sudo install -m 0644 "${REMOTE_APP}/systemd/ce224-hmi.service" /etc/systemd/system/
sudo install -m 0644 "${REMOTE_APP}/systemd/ce224-web.service" /etc/systemd/system/
# Bắt buộc tải lại cấu hình unit để systemd nhận mọi thay đổi mới trong 4 file `.service`
sudo systemctl daemon-reload
# Đảm bảo dịch vụ Web HMI đã được bật tự khởi động lúc boot
sudo systemctl enable ce224-web.service

# ------------------------------------------------------------------------------
# GIAI ĐOẠN CD 3/4: Khởi động lại 4 service theo đúng thứ tự nguồn -> tiêu thụ
# ------------------------------------------------------------------------------
echo "=== [CD 3/4] Khởi động lại 4 service theo đúng thứ tự phụ thuộc ==="
# Bước 1: Khởi động lại Gateway TCP trước vì đây là Single-Writer tạo SHM và `ctrl.sock`
sudo systemctl restart ce224-tcp.service
# Đệm chờ 1 giây để vùng nhớ SHM và socket điều khiển ổn định hoàn toàn
sleep 1
# Bước 2: Khởi động lại đồng thời 3 dịch vụ tầng tiêu thụ (DB, HMI LCD, Web Flask)
sudo systemctl restart ce224-db.service ce224-hmi.service ce224-web.service
# Chờ 2 giây để các tiến trình hoàn tất khởi tạo (bind `db.sock`, SPI LCD, Waitress port 5000)
sleep 2

# ------------------------------------------------------------------------------
# GIAI ĐOẠN CD 4/4: Kiểm thử khói (Smoke Test) & Cơ chế Tự động Khôi phục (Auto-Rollback)
# ------------------------------------------------------------------------------
echo "=== [CD 4/4] Post-Deploy Smoke Test & Auto-Rollback ==="
# Kiểm tra im lặng (`--quiet`, chỉ lấy mã thoát) xem CẢ 4 service đều đang ở trạng thái
# `active (running)` hay không. Chỉ cần 1 trong 4 service bị crash/failed là kích hoạt Rollback!
if ! systemctl is-active --quiet ce224-tcp.service || \
   ! systemctl is-active --quiet ce224-db.service || \
   ! systemctl is-active --quiet ce224-hmi.service || \
   ! systemctl is-active --quiet ce224-web.service; then
    # Ghi thông báo lỗi nghiêm trọng ra luồng stderr (`>&2`)
    echo "[ERROR] Service không healthy sau deploy -> TỰ ĐỘNG ROLLBACK!" >&2
    # Khôi phục lại file nhị phân Gateway TCP phiên bản cũ đã sao lưu trước đó
    if [ -f "${BACKUP_DIR}/ce224_tcp_server" ]; then
        sudo cp "${BACKUP_DIR}/ce224_tcp_server" "${REMOTE_APP}/tcp/ce224_tcp_server"
    fi
    # Khôi phục lại file nhị phân HMI LVGL phiên bản cũ đã sao lưu trước đó
    if [ -f "${BACKUP_DIR}/ce224_hmi" ]; then
        sudo cp "${BACKUP_DIR}/ce224_hmi" "${REMOTE_APP}/hmi_lvgl/ce224_hmi"
    fi
    # Khởi động lại toàn bộ 4 service bằng bản nhị phân ổn định cũ để khôi phục vận hành
    sudo systemctl restart ce224-tcp.service ce224-db.service ce224-hmi.service ce224-web.service
    # Thoát với mã lỗi 1 để pipeline CI/CD trên máy Host biết lần deploy này thất bại
    exit 1
fi

# Kiểm thử khói giao tiếp IPC thực tế bằng Python 3 (heredoc `'PYEOF'` đọc từ stdin):
# Không chỉ tin vào trạng thái `active` của systemd, bước này thực sự mở kết nối tới
# 2 Unix Domain Socket và kiểm tra phản hồi JSON `"status": "ok"` ở tầng ứng dụng.
sudo python3 - << 'PYEOF'
# Dùng thư viện chuẩn `socket` (giao tiếp Unix Domain Socket) và `json` (giải mã phản hồi)
import socket, json
# Duyệt lần lượt 2 socket cốt lõi của hệ thống cùng gói lệnh PING tương ứng (kết thúc bằng \n):
#   - `/run/ce224/ctrl.sock`: kênh điều khiển trực tiếp của `ce224-tcp.service`
#   - `/run/ce224/db.sock`  : kênh truy vấn/quản trị của `ce224-db.service`
for path, req in [
    ("/run/ce224/ctrl.sock", '{"cmd":"PING"}\n'),
    ("/run/ce224/db.sock",   '{"action":"ping"}\n'),
]:
    # Tạo Unix Domain Socket kiểu luồng (AF_UNIX + SOCK_STREAM), tự đóng sạch nhờ `with`
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        # Đặt giới hạn thời gian chờ 2.0 giây để tránh treo vô hạn nếu server bị kẹt
        s.settimeout(2.0)
        # Kết nối tới file socket trên RAM tmpfs
        s.connect(path)
        # Gửi trọn vẹn chuỗi lệnh JSON PING dạng byte UTF-8
        s.sendall(req.encode())
        # Đọc tối đa 512 byte phản hồi, bỏ khoảng trắng/xuống dòng và parse thành dict JSON
        resp = json.loads(s.recv(512).decode().strip())
        # Xác nhận bắt buộc trường "status" phải bằng "ok"; nếu sai sẽ ném AssertionError
        # làm tiến trình Python thoát mã lỗi != 0 và báo deploy thất bại
        assert resp.get("status") == "ok", f"Bad response from {path}: {resp}"
        # In kết quả kiểm thử thành công cho từng socket
        print(f"  [SMOKE OK] {path} -> {resp}")
PYEOF

echo "=== DEPLOY THÀNH CÔNG 100% ==="
REMOTE_EOF
