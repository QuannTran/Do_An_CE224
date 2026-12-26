#!/usr/bin/env python3
"""
manual_verify_after_reboot.py — Công cụ tự kiểm tra hệ thống CE224 v2 SAU KHI `sudo reboot`.

Cách dùng trên Orange Pi Zero 3W:
  1. Kiểm tra dịch vụ, bảo mật user ce224, SHM 128 B, tmpfs live_state & chart.bin:
       python3 /opt/ce224/manual_verify_after_reboot.py
  2. Nạp 20 điểm nhiệt độ mẫu chuẩn cho ngày hiện tại:
       sudo -u ce224 python3 /opt/ce224/manual_verify_after_reboot.py --seed
  3. Theo dõi trực tiếp SHM thay đổi khi ESP32 gửi hoặc bấm nút vật lý:
       python3 /opt/ce224/manual_verify_after_reboot.py --watch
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
import time
import zlib

SHM_PATH = "/dev/shm/ce224_shm"
CTRL_SOCK = "/run/ce224/ctrl.sock"
DB_SOCK = "/run/ce224/db.sock"
CHART_BIN = "/run/ce224/chart.bin"
LIVE_JSON = "/run/ce224/live_state.json"
DB_PATH = "/var/lib/ce224/sensor_data.db"

SHM_STRUCT = struct.Struct("<6I 3f 3I 2Q 2I 24s 32s")
FACE_NAMES = {
    0: "FACE_SAD (<30%)",
    1: "FACE_NORMAL",
    2: "FACE_HAPPY (>60%)",
    3: "FACE_HOT (>35°C)",
    4: "FACE_FAULT / OFFLINE",
}


def read_shm() -> dict:
    with open(SHM_PATH, "rb") as f:
        mm = mmap.mmap(f.fileno(), SHM_STRUCT.size, access=mmap.ACCESS_READ)
        try:
            for _ in range(30):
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
                        "flags": flds[4],
                        "fault": flds[5],
                        "temp": round(flds[6], 1),
                        "air": round(flds[7], 1),
                        "soil": round(flds[8], 1),
                        "face": flds[9],
                        "motor": flds[10],
                        "auto": flds[11],
                        "rx_cnt": flds[14],
                        "ts": flds[16].split(b"\x00", 1)[0].decode("utf-8", "replace"),
                        "status": flds[17].split(b"\x00", 1)[0].decode("utf-8", "replace"),
                    }
            raise RuntimeError("Seqlock read timeout")
        finally:
            mm.close()


def seed_20_points() -> None:
    today = datetime.date.today()
    d_m3 = (today - datetime.timedelta(days=3)).isoformat()
    d_m2 = (today - datetime.timedelta(days=2)).isoformat()
    d_m1 = (today - datetime.timedelta(days=1)).isoformat()
    d_0 = today.isoformat()
    pts = [
        (f"{d_m3}T08:00:00", 19.0, 78.0, 55.0, 1),
        (f"{d_m3}T12:00:00", 28.0, 62.0, 50.0, 1),
        (f"{d_m3}T16:00:00", 30.5, 58.0, 46.0, 1),
        (f"{d_m3}T20:00:00", 23.5, 72.0, 44.0, 1),
        (f"{d_m2}T08:00:00", 21.0, 74.0, 42.0, 1),
        (f"{d_m2}T12:00:00", 29.5, 60.0, 39.0, 1),
        (f"{d_m2}T16:00:00", 33.0, 54.0, 35.0, 1),
        (f"{d_m2}T20:00:00", 25.0, 68.0, 65.0, 2),
        (f"{d_m1}T08:00:00", 22.0, 71.0, 48.0, 1),
        (f"{d_m1}T12:00:00", 31.0, 56.0, 40.0, 1),
        (f"{d_m1}T16:00:00", 34.5, 51.0, 32.0, 1),
        (f"{d_m1}T20:00:00", 26.0, 67.0, 52.0, 1),
        (f"{d_0}T00:00:00", 20.5, 76.0, 43.0, 1),
        (f"{d_0}T02:00:00", 21.5, 75.0, 41.0, 1),
        (f"{d_0}T04:00:00", 23.0, 73.0, 38.0, 1),
        (f"{d_0}T06:00:00", 24.0, 70.0, 34.0, 1),
        (f"{d_0}T07:00:00", 28.5, 64.0, 28.0, 0),
        (f"{d_0}T08:00:00", 35.0, 55.0, 45.0, 1),
        (f"{d_0}T09:00:00", 38.5, 48.0, 62.0, 3),
        (f"{d_0}T10:00:00", 31.0, 62.0, 68.0, 2),
    ]
    conn = sqlite3.connect(DB_PATH, timeout=5.0)
    conn.execute("DELETE FROM sensor_readings;")
    conn.executemany(
        "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
        "VALUES (?, ?, ?, ?, ?)",
        pts,
    )
    conn.commit()
    conn.close()
    print(f"[SEED] Đã nạp 20 điểm chuẩn cho ngày {d_0} vào {DB_PATH}")


def check_system() -> None:
    print("=== KIỂM TRA HỆ THỐNG CE224 v2 SAU REBOOT ===")
    try:
        bufsiz = int(open("/sys/module/spidev/parameters/bufsiz").read().strip())
        print(f"1. spidev.bufsiz = {bufsiz} B (driver mặc định chạy chunked 4096 B @ 16 MHz — Buffered SPI Transfer)")
    except OSError:
        print("1. Không đọc được spidev.bufsiz")

    for svc in ("ce224-tcp.service", "ce224-db.service", "ce224-hmi.service"):
        st = subprocess.run(["systemctl", "is-active", svc], capture_output=True, text=True).stdout.strip()
        usr = subprocess.run(["systemctl", "show", "-p", "User", "--value", svc], capture_output=True, text=True).stdout.strip()
        print(f"2. {svc:18s} = {st:8s} (User={usr})")

    tz = subprocess.run(["timedatectl", "show", "-p", "Timezone", "--value"], capture_output=True, text=True).stdout.strip()
    print(f"3. Timezone          = {tz or 'unknown'} | Local now = {datetime.datetime.now().isoformat(timespec='seconds')}")

    shm = read_shm()
    print(
        f"4. SHM (128B, seq={shm['seq']}): T={shm['temp']}°C H={shm['air']}% S={shm['soil']}% "
        f"| {FACE_NAMES.get(shm['face'], shm['face'])} | Mode={'AUTO' if shm['auto'] else 'MANUAL'} "
        f"| Pump={shm['motor']} | Rx={shm['rx_cnt']} | Status={shm['status']}"
    )

    if os.path.exists(LIVE_JSON):
        with open(LIVE_JSON, "r", encoding="utf-8") as f:
            print(f"5. tmpfs live_state  = {f.read().strip()}")

    if os.path.exists(CHART_BIN):
        raw = open(CHART_BIN, "rb").read()
        crc_ok = len(raw) == 600 and struct.unpack_from("<I", raw, 592)[0] == (zlib.crc32(raw[:592]) & 0xFFFFFFFF)
        print(f"6. tmpfs chart.bin   = {len(raw)} B | CRC32={'OK' if crc_ok else 'FAIL'}")


def watch_shm() -> None:
    print("Đang theo dõi /dev/shm/ce224_shm (Ctrl+C để thoát)...")
    last_seq = -1
    while True:
        s = read_shm()
        if s["seq"] != last_seq:
            last_seq = s["seq"]
            print(
                f"[{s['ts']}] seq={s['seq']} T={s['temp']}°C H={s['air']}% S={s['soil']}% "
                f"Mode={'AUTO' if s['auto'] else 'MANUAL'} Pump={s['motor']} "
                f"Face={FACE_NAMES.get(s['face'], s['face'])} Status={s['status']}",
                flush=True,
            )
        time.sleep(0.25)


def main() -> int:
    parser = argparse.ArgumentParser(description="CE224 v2 Post-Reboot Verification Tool")
    parser.add_argument("--seed", action="store_true", help="Nạp 20 điểm mẫu chuẩn")
    parser.add_argument("--watch", action="store_true", help="Theo dõi SHM thời gian thực")
    args = parser.parse_args()

    if args.seed:
        seed_20_points()
    check_system()
    if args.watch:
        watch_shm()
    return 0


if __name__ == "__main__":
    sys.exit(main())
