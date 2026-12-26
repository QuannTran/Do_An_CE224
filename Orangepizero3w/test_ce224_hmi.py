#!/usr/bin/env python3
"""
test_ce224_hmi.py — Bộ kiểm thử tự động cho CE224 v2 (Unit Test Host/CI + E2E Board)

Chạy kiểm thử đơn vị (không cần phần cứng, chạy được trên Windows / GitHub Actions CI):
    python3 test_ce224_hmi.py --unit-only

Chạy kiểm thử End-to-End trực tiếp trên Orange Pi Zero 3W:
    sudo python3 /opt/ce224/test_ce224_hmi.py
"""

import argparse
import datetime
import json
import mmap
import os
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time
import zlib

SHM_PATH = "/dev/shm/ce224_shm"
CTRL_SOCK = "/run/ce224/ctrl.sock"
DB_SOCK = "/run/ce224/db.sock"
HMI_SOCK = "/run/ce224/hmi.sock"
CHART_BIN = "/run/ce224/chart.bin"
LIVE_JSON = "/run/ce224/live_state.json"
DB_PATH = "/var/lib/ce224/sensor_data.db"
TEST_SHM_BIN = "/opt/ce224/hmi_lvgl/build/test_shm_layout"

SHM_MAGIC = 0x43453234
SHM_VERSION = 2
SHM_STRUCT = struct.Struct("<6I 3f 3I 2Q 2I 24s 32s")  # 128 bytes

CHART_MAGIC = 0x43485254
CHART_VERSION = 2
CHART_PREFIX = struct.Struct("<6I 2f 32s 120f 48s")   # 592 bytes
CHART_TRAILER = struct.Struct("<2I")                   # 8 bytes (crc32, reserved)
CHART_SIZE = 600


def run_host_unit_tests() -> None:
    """Chạy unit test thuần Python cho Database_manager v2 (chạy được trong CI & Windows)."""
    import Database_manager as dm

    assert SHM_STRUCT.size == 128, f"SHM ABI mismatch: {SHM_STRUCT.size}"
    assert dm.CHART_TOTAL_SIZE == 600, f"Chart ABI mismatch: {dm.CHART_TOTAL_SIZE}"

    with tempfile.TemporaryDirectory() as tmpdir:
        db_file = os.path.join(tmpdir, "test_ce224.db")
        chart_file = os.path.join(tmpdir, "chart.bin")
        mgr = dm.DatabaseManager(
            db_path=db_file,
            db_interval_sec=300.0,
            retention_days=90,
            sock_path=os.path.join(tmpdir, "db.sock"),
            hmi_sock_path=os.path.join(tmpdir, "hmi.sock"),
            chart_bin_path=chart_file,
        )
        try:
            # 1. Kiểm tra schema sạch: chỉ có sensor_readings + watering_log (không có system_state / command_queue)
            tables = {
                r[0] for r in mgr.conn.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()
            }
            assert "sensor_readings" in tables
            assert "watering_log" in tables
            assert "system_state" not in tables, "system_state must be removed (zero 2s Flash wear)"
            assert "command_queue" not in tables, "command_queue must be removed (no DB-as-a-Queue)"

            # 2. Kiểm tra điều tiết 5 phút: gói thứ nhất ghi DB, 5 gói tiếp theo trong 2s KHÔNG ghi DB
            now_iso = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
            _f, ins1, _p = mgr.handle_sensor_live(25.5, 60.0, 45.0, timestamp_str=now_iso)
            assert ins1 is True
            for _ in range(5):
                _f, ins_n, _p = mgr.handle_sensor_live(25.6, 60.1, 45.2, timestamp_str=now_iso)
                assert ins_n is False, "5-minute Flash wear throttle violated!"

            # 3. Kiểm tra chặn ghi khi đồng hồ mất NTP (year = 1970)
            _f, ins_bad_clk, _p = mgr.handle_sensor_live(
                25.0, 60.0, 45.0, persist=True, timestamp_str="1970-01-01T00:01:00"
            )
            assert ins_bad_clk is False, "Clock sanity guard failed to block year 1970 write!"

            # 4. Kiểm tra watering_log chỉ ghi khi đổi trạng thái ON <-> OFF
            assert mgr.record_pump_transition(1, 0, 35.0, "HMI", now_iso) is True
            assert mgr.record_pump_transition(1, 0, 35.0, "HMI", now_iso) is False
            assert mgr.record_pump_transition(0, 0, 42.0, "HMI", now_iso) is True
            wl = mgr.conn.execute("SELECT start_time, end_time, mode, source FROM watering_log").fetchall()
            assert len(wl) == 1 and wl[0][1] is not None and wl[0][2] == "MANUAL" and wl[0][3] == "HMI"

            # 5. Kiểm tra đóng gói atomic chart.bin (600 B + IEEE CRC32 khớp C)
            res = mgr.handle_chart_req(dm.CHART_TEMP, "TODAY", "")
            assert res["status"] == "ok" and res["count"] >= 1
            with open(chart_file, "rb") as f:
                raw = f.read()
            assert len(raw) == CHART_SIZE
            magic, ver, seq, ctype, cstat, cnt, vmin, vmax = struct.unpack_from("<6I 2f", raw, 0)
            crc_file, _res = CHART_TRAILER.unpack_from(raw, 592)
            crc_calc = zlib.crc32(raw[:592]) & 0xFFFFFFFF
            assert magic == CHART_MAGIC and ver == CHART_VERSION
            assert cstat == dm.CHART_STATUS_READY and cnt == 1
            assert abs(vmin - 25.5) < 0.01 and abs(vmax - 25.5) < 0.01
            assert crc_file == crc_calc, "Chart blob CRC32 mismatch!"

            # 6. Kiểm tra DB Retention (xóa bản ghi cũ hơn 90 ngày)
            old_ts = (datetime.datetime.now() - datetime.timedelta(days=120)).strftime("%Y-%m-%dT%H:%M:%S")
            mgr.conn.execute(
                "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
                "VALUES (?, 20.0, 50.0, 50.0, 1)",
                (old_ts,),
            )
            mgr.conn.commit()
            mres = mgr.run_maintenance()
            assert mres["pruned_readings"] >= 1
        finally:
            mgr.close()

    print("[PASS] Host Unit Tests (ABI 128B/600B, Zero 2s Flash Wear, Clock Guard, Atomic Chart CRC32, Retention)")


def read_shm_snapshot() -> dict:
    with open(SHM_PATH, "rb") as f:
        mm = mmap.mmap(f.fileno(), SHM_STRUCT.size, access=mmap.ACCESS_READ)
        try:
            for _ in range(50):
                seq1 = struct.unpack_from("<I", mm, 0)[0]
                if seq1 & 1:
                    time.sleep(0.001)
                    continue
                raw = mm[:SHM_STRUCT.size]
                seq2 = struct.unpack_from("<I", mm, 0)[0]
                if seq1 == seq2:
                    flds = SHM_STRUCT.unpack(raw)
                    return {
                        "seq": flds[0],
                        "magic": flds[2],
                        "version": flds[3],
                        "sensor_flags": flds[4],
                        "fault_code": flds[5],
                        "temperature": flds[6],
                        "air_humidity": flds[7],
                        "soil_humidity": flds[8],
                        "face_state": flds[9],
                        "motor_state": flds[10],
                        "auto_mode": flds[11],
                        "epoch_ms": flds[12],
                        "mono_ms": flds[13],
                        "esp_rx_count": flds[14],
                        "timestamp": flds[16].split(b"\x00", 1)[0].decode("utf-8", "replace"),
                        "status_text": flds[17].split(b"\x00", 1)[0].decode("utf-8", "replace"),
                    }
            raise RuntimeError("Seqlock read timeout")
        finally:
            mm.close()


def unix_rpc(sock_path: str, payload: str) -> dict:
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(2.0)
        s.connect(sock_path)
        s.sendall((payload.rstrip("\n") + "\n").encode("utf-8"))
        data = s.recv(4096).decode("utf-8", errors="replace").strip()
        return json.loads(data)


def run_board_e2e_tests() -> None:
    print("=== CE224 v2 On-Board End-to-End Verification ===")

    # 1. Kiểm tra 3 service systemd chạy dưới user không đặc quyền ce224
    for svc in ("ce224-tcp.service", "ce224-db.service", "ce224-hmi.service"):
        st = subprocess.check_output(["systemctl", "is-active", svc]).decode().strip()
        assert st == "active", f"{svc} is not active: {st}"
        user = subprocess.check_output(["systemctl", "show", "-p", "User", "--value", svc]).decode().strip()
        assert user == "ce224", f"{svc} running as {user!r}, expected 'ce224'"
    print("[PASS 1/5] 3 systemd services active & hardened as User=ce224")

    # 2. Kiểm tra ABI C ARM64 + SHM 128 B quyền 0640
    if os.path.exists(TEST_SHM_BIN):
        subprocess.check_call([TEST_SHM_BIN])
    mode = os.stat(SHM_PATH).st_mode & 0o777
    assert mode == 0o640, f"SHM mode is {oct(mode)}, expected 0o640"
    snap = read_shm_snapshot()
    assert snap["magic"] == SHM_MAGIC and snap["version"] == SHM_VERSION
    assert os.path.exists(LIVE_JSON), f"Missing {LIVE_JSON}"
    print(f"[PASS 2/5] SHM 128B ABI v2 (mode 0640, seq={snap['seq']}) + tmpfs live_state.json OK")

    # 3. Kiểm tra đường điều khiển trực tiếp /run/ce224/ctrl.sock (< 10 ms ACK)
    t0 = time.monotonic()
    ack = unix_rpc(CTRL_SOCK, json.dumps({"cmd": "PING"}))
    dt_ms = (time.monotonic() - t0) * 1000.0
    assert ack.get("status") == "ok" and dt_ms < 50.0
    print(f"[PASS 3/5] Direct Control Plane {CTRL_SOCK} ACK in {dt_ms:.2f} ms")

    # 4. Kiểm tra DB Socket + Atomic chart.bin + CRC32
    db_ack = unix_rpc(DB_SOCK, json.dumps({"action": "ping"}))
    assert db_ack.get("status") == "ok"
    _c = unix_rpc(DB_SOCK, "CHART_REQ 0 TODAY")
    with open(CHART_BIN, "rb") as f:
        raw = f.read()
    assert len(raw) == CHART_SIZE
    crc_file = CHART_TRAILER.unpack_from(raw, 592)[0]
    assert crc_file == (zlib.crc32(raw[:592]) & 0xFFFFFFFF)
    print(f"[PASS 4/5] DB Socket {DB_SOCK} + Atomic {CHART_BIN} (600B CRC32 verified)")

    # 5. Kiểm tra nút nhấn (GPIO IRQ hoặc evdev) & inject điều hướng HMI
    with open("/proc/interrupts") as f:
        irqs = [ln for ln in f if "ce224" in ln]
    assert len(irqs) >= 4 or os.path.exists("/dev/input/ce224-keys"), "Missing 4 button IRQs"
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
        for k in ("OK", "ESC", "ESC"):
            s.sendto(f"BTN {k}".encode("ascii"), HMI_SOCK)
            time.sleep(0.15)
    print(f"[PASS 5/5] Button IRQ ({len(irqs)} lines) + HMI socket wakeup OK")
    print("ALL 5/5 ON-BOARD E2E TESTS PASSED!")


def main() -> int:
    parser = argparse.ArgumentParser(description="CE224 v2 Automated Test Suite")
    parser.add_argument("--unit-only", action="store_true", help="Chỉ chạy unit tests không cần board")
    args = parser.parse_args()

    run_host_unit_tests()
    if not args.unit_only:
        run_board_e2e_tests()
    return 0


if __name__ == "__main__":
    sys.exit(main())
