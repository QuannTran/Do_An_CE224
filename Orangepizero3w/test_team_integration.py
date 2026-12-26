#!/usr/bin/env python3
"""
test_team_integration.py — Kiểm thử tích hợp CE224 v2 thực chiến với 3 Service thật:
  - ce224-tcp.service (Single-Writer C11 Atomic SHM 128B + UDP 5000 + TCP 5007/8080
                       + Direct Control /run/ce224/ctrl.sock + Sensor Diagnostics
                       + ESP32 AUTO Delegation + tmpfs /run/ce224/live_state.json)
  - ce224-db.service  (SQLite WAL Zero 2s Flash Wear + Atomic /run/ce224/chart.bin CRC32)
  - ce224-hmi.service (LVGL 10 màn hình + Buffered SPI 16MHz/4096B + Dual IRQ)

Chạy trực tiếp trên Orange Pi Zero 3W:
    sudo python3 /opt/ce224/test_team_integration.py
"""

import datetime
import json
import mmap
import os
import socket
import sqlite3
import struct
import subprocess
import sys
import threading
import time
import zlib

SHM_PATH = "/dev/shm/ce224_shm"
CTRL_SOCK = "/run/ce224/ctrl.sock"
DB_SOCK = "/run/ce224/db.sock"
HMI_SOCK = "/run/ce224/hmi.sock"
CHART_BIN = "/run/ce224/chart.bin"
LIVE_JSON = "/run/ce224/live_state.json"
DB_PATH = "/var/lib/ce224/sensor_data.db"

SHM_MAGIC = 0x43453234
SHM_VERSION = 2
SHM_STRUCT = struct.Struct("<6I 3f 3I 2Q 2I 24s 32s")

CHART_MAGIC = 0x43485254
CHART_TRAILER = struct.Struct("<2I")

FLAG_SENSOR_VALID = 1 << 0
FLAG_SENSOR_FAULT = 1 << 1
FLAG_ESP_CONNECTED = 1 << 2


def read_shm() -> dict:
    with open(SHM_PATH, "rb") as f:
        mm = mmap.mmap(f.fileno(), SHM_STRUCT.size, access=mmap.ACCESS_READ)
        try:
            for _ in range(50):
                s1 = struct.unpack_from("<I", mm, 0)[0]
                if s1 & 1:
                    time.sleep(0.001)
                    continue
                raw = mm[:SHM_STRUCT.size]
                s2 = struct.unpack_from("<I", mm, 0)[0]
                if s1 == s2:
                    flds = SHM_STRUCT.unpack(raw)
                    return {
                        "seq": flds[0],
                        "magic": flds[2],
                        "version": flds[3],
                        "flags": flds[4],
                        "fault_code": flds[5],
                        "temp": round(flds[6], 2),
                        "air": round(flds[7], 2),
                        "soil": round(flds[8], 2),
                        "face": flds[9],
                        "motor": flds[10],
                        "auto": flds[11],
                        "status": flds[17].split(b"\x00", 1)[0].decode("utf-8", "replace"),
                    }
            raise RuntimeError("Seqlock timeout")
        finally:
            mm.close()


def unix_rpc(sock_path: str, obj_or_str) -> dict:
    line = json.dumps(obj_or_str) if isinstance(obj_or_str, dict) else str(obj_or_str)
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(3.0)
        s.connect(sock_path)
        s.sendall((line.rstrip("\n") + "\n").encode("utf-8"))
        return json.loads(s.recv(4096).decode("utf-8").strip())


def test_t1_discovery_and_telemetry() -> None:
    print("[T1] UDP 5000 Discovery + TCP 5007 Telemetry + Single-Writer SHM + tmpfs live_state.json")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
        u.settimeout(2.0)
        u.sendto(b"HELLO_RX", ("127.0.0.1", 5000))
        data, _ = u.recvfrom(64)
        assert data == b"HELLO_ACK", f"Bad UDP ack: {data}"

    with socket.create_connection(("127.0.0.1", 5007), timeout=2.0) as tcp:
        tcp.settimeout(2.0)
        pkt = json.dumps({
            "device": "esp32-test",
            "temperature": 26.5,
            "humidity": 61.0,
            "soil_moisture": 48.0,
            "timestamp": 12000,
        }) + "\n"
        tcp.sendall(pkt.encode("utf-8"))
        reply = json.loads(tcp.recv(1024).decode("utf-8").strip())
        assert reply["sensor_ok"] == 1 and reply["max_pump_sec"] == 60 and reply["heartbeat_timeout_sec"] == 15

    time.sleep(0.1)
    shm = read_shm()
    assert shm["temp"] == 26.5 and shm["air"] == 61.0 and shm["soil"] == 48.0
    assert (shm["flags"] & FLAG_SENSOR_VALID) != 0 and (shm["flags"] & FLAG_ESP_CONNECTED) != 0
    with open(LIVE_JSON, "r", encoding="utf-8") as f:
        live = json.load(f)
    assert abs(live["temperature"] - 26.5) < 0.01 and live["sensor_valid"] is True
    print("  -> PASS T1")


def test_t2_sensor_plausibility_fault() -> None:
    print("[T2] Sensor Plausibility Fault (soil=0.0% open probe -> FACE_FAULT, không tưới mù)")
    with socket.create_connection(("127.0.0.1", 5007), timeout=2.0) as tcp:
        tcp.settimeout(2.0)
        pkt = json.dumps({
            "device": "esp32-test",
            "temperature": 27.0,
            "humidity": 60.0,
            "soil_moisture": 0.0,
            "timestamp": 14000,
        }) + "\n"
        tcp.sendall(pkt.encode("utf-8"))
        reply = json.loads(tcp.recv(1024).decode("utf-8").strip())
        assert reply["sensor_ok"] == 0 and reply["face"] == 4

    shm = read_shm()
    assert (shm["flags"] & FLAG_SENSOR_FAULT) != 0 and shm["face"] == 4 and shm["fault_code"] == 5
    print(f"  -> PASS T2 (fault_code={shm['fault_code']}, status={shm['status']!r})")


def test_t3_direct_control_and_esp32_auto_delegation() -> None:
    print("[T3] Direct Control /run/ce224/ctrl.sock + ESP32 AUTO Delegation (không chạy logic AUTO trên OPI)")
    with socket.create_connection(("127.0.0.1", 5007), timeout=2.0) as esp:
        esp.settimeout(2.0)
        # 1. Chuyển AUTO trực tiếp qua ctrl.sock -> ESP32 nhận ngay SET_MODE AUTO
        ack = unix_rpc(CTRL_SOCK, {"cmd": "SET_MODE", "auto_mode": 1, "source": "TEST"})
        assert ack["status"] == "ok" and ack["auto_mode"] == 1
        pushed = json.loads(esp.recv(1024).decode("utf-8").strip())
        assert pushed["cmd"] == "SET_MODE" and pushed["mode"] == "AUTO"

        # 2. Ở chế độ AUTO, ESP32 tự quyết định bật bơm ("pump": 1) -> OPI chỉ phản ánh, không ghi đè!
        pkt = json.dumps({
            "device": "esp32-test",
            "temperature": 29.0,
            "humidity": 60.0,
            "soil_moisture": 50.0,
            "pump": 1,
            "timestamp": 16000,
        }) + "\n"
        esp.sendall(pkt.encode("utf-8"))
        resp = json.loads(esp.recv(1024).decode("utf-8").strip())
        assert resp["mode"] == "AUTO" and resp["pump"] == 1
        assert read_shm()["motor"] == 1

        # 3. Chuyển MANUAL OFF trực tiếp qua ctrl.sock -> push tức thì xuống ESP32
        ack2 = unix_rpc(CTRL_SOCK, {"cmd": "SET_MOTOR", "motor_state": 0, "auto_mode": 0, "source": "TEST"})
        assert ack2["status"] == "ok" and ack2["motor_state"] == 0
        pushed2 = json.loads(esp.recv(1024).decode("utf-8").strip())
        assert pushed2["cmd"] == "SET_MOTOR" and pushed2["pump"] == 0 and pushed2["mode"] == "MANUAL"
    print("  -> PASS T3")


def test_t4_zero_2s_flash_wear_and_chart_crc32() -> None:
    print("[T4] Zero 2s Flash Wear + Atomic chart.bin (600B + CRC32)")
    conn = sqlite3.connect(f"file:{DB_PATH}?mode=ro", uri=True, timeout=5.0)
    before_cnt = conn.execute("SELECT COUNT(*) FROM sensor_readings").fetchone()[0]
    conn.close()

    with socket.create_connection(("127.0.0.1", 5007), timeout=2.0) as esp:
        esp.settimeout(2.0)
        for i in range(4):
            pkt = json.dumps({
                "device": "esp32-test",
                "temperature": 25.0 + i * 0.2,
                "humidity": 62.0,
                "soil_moisture": 55.0,
                "timestamp": 20000 + i * 2000,
            }) + "\n"
            esp.sendall(pkt.encode("utf-8"))
            _ = esp.recv(1024)
            time.sleep(0.05)

    time.sleep(0.2)
    conn = sqlite3.connect(f"file:{DB_PATH}?mode=ro", uri=True, timeout=5.0)
    after_cnt = conn.execute("SELECT COUNT(*) FROM sensor_readings").fetchone()[0]
    conn.close()
    assert (after_cnt - before_cnt) <= 1, f"Flash throttle broken: {before_cnt} -> {after_cnt}"

    cres = unix_rpc(DB_SOCK, "CHART_REQ 0 DAYS 3")
    assert cres["status"] in ("ok", "empty")
    with open(CHART_BIN, "rb") as f:
        raw = f.read()
    assert len(raw) == 600
    assert CHART_TRAILER.unpack_from(raw, 592)[0] == (zlib.crc32(raw[:592]) & 0xFFFFFFFF)
    print(f"  -> PASS T4 (DB delta={after_cnt - before_cnt}, chart.bin CRC32 valid)")


def test_t5_concurrent_flask_wal_reads() -> None:
    print("[T5] 4-Thread Concurrent Web Flask WAL Reads (200 queries, 0 lock errors)")
    errors = []

    def worker():
        try:
            c = sqlite3.connect(f"file:{DB_PATH}?mode=ro", uri=True, timeout=5.0)
            c.execute("PRAGMA busy_timeout=5000;")
            for _ in range(50):
                _ = c.execute("SELECT id, temperature FROM sensor_readings ORDER BY id DESC LIMIT 10").fetchall()
                with open(LIVE_JSON, "r", encoding="utf-8") as lf:
                    _ = json.load(lf)
            c.close()
        except Exception as exc:
            errors.append(exc)

    threads = [threading.Thread(target=worker) for _ in range(4)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    assert not errors, f"Concurrent Flask errors: {errors}"
    print("  -> PASS T5 (200 WAL queries + 200 tmpfs live_state reads, 0 errors)")


def main() -> int:
    test_t1_discovery_and_telemetry()
    test_t2_sensor_plausibility_fault()
    test_t3_direct_control_and_esp32_auto_delegation()
    test_t4_zero_2s_flash_wear_and_chart_crc32()
    test_t5_concurrent_flask_wal_reads()
    print("\nALL CE224 v2 TEAM INTEGRATION TESTS PASSED (T1..T5)!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
