#!/usr/bin/env python3
"""
TDD test suite for CE224 v2 Flask Web HMI backend.
Covers:
  - Live telemetry reading from tmpfs JSON (normal, stale >15s, waiting, sensor fault, missing file)
  - Direct control plane RPC over Unix SOCK_STREAM (/run/ce224/ctrl.sock) with ACK/NACK/timeout
  - Emergency stop & Virtual LCD remote button injection (/run/ce224/hmi.sock)
  - SQLite WAL read-only history, charts (TIME / DAYS / ALL), watering_log pagination
  - Safe Read-Only SQL Explorer abuse cases (DROP/INSERT/UPDATE/ATTACH/multi-statement rejected)
  - CSV export & formula-injection escaping
  - Boundary input validation, consistent error envelopes, CSRF/Origin checks, security headers
"""

import json
import os
import socket
import sqlite3
import tempfile
import threading
import time
import unittest
from pathlib import Path
import sys

WEB_DIR = Path(__file__).resolve().parents[1]
if str(WEB_DIR) not in sys.path:
    sys.path.insert(0, str(WEB_DIR))

from app import create_app  # noqa: E402
from config import WebConfig  # noqa: E402


def _seed_test_db(db_path: str) -> None:
    conn = sqlite3.connect(db_path)
    conn.execute("PRAGMA journal_mode=WAL;")
    conn.executescript(
        """
        CREATE TABLE sensor_readings (
            id            INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp     TEXT    NOT NULL,
            temperature   REAL    NOT NULL,
            air_humidity  REAL    NOT NULL,
            soil_humidity REAL    NOT NULL,
            face_state    INTEGER NOT NULL DEFAULT 1,
            created_at    DATETIME DEFAULT CURRENT_TIMESTAMP
        );
        CREATE TABLE watering_log (
            id               INTEGER PRIMARY KEY AUTOINCREMENT,
            start_time       TEXT    NOT NULL,
            end_time         TEXT,
            mode             TEXT    NOT NULL,
            source           TEXT    NOT NULL DEFAULT 'HMI',
            trigger_humidity REAL
        );
        """
    )
    now_date = time.strftime("%Y-%m-%d")
    readings = [
        (f"{now_date}T00:05:00", 24.5, 70.0, 62.0, 2),
        (f"{now_date}T00:10:00", 26.0, 66.5, 48.0, 1),
        (f"{now_date}T00:15:00", 36.2, 54.0, 25.0, 3),
        (f"{now_date}T00:20:00", 28.4, 61.0, 22.0, 0),
    ]
    conn.executemany(
        "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
        "VALUES (?, ?, ?, ?, ?)",
        readings,
    )
    logs = [
        (f"{now_date}T00:16:00", f"{now_date}T00:16:45", "AUTO", "TCP", 25.0),
        (f"{now_date}T00:21:00", f"{now_date}T00:21:30", "MANUAL", "=WEB+1", 22.0),
    ]
    conn.executemany(
        "INSERT INTO watering_log (start_time, end_time, mode, source, trigger_humidity) "
        "VALUES (?, ?, ?, ?, ?)",
        logs,
    )
    conn.commit()
    conn.close()


class FakeUnixCtrlServer:
    """Minimal fake AF_UNIX SOCK_STREAM server mimicking ce224_tcp_server /run/ce224/ctrl.sock."""

    def __init__(self, sock_path: str):
        self.sock_path = sock_path
        self.received: list[dict] = []
        self.auto_mode = 0
        self.motor_state = 0
        self.esp_connected = True
        self._stop = threading.Event()
        self._srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        if os.path.exists(sock_path):
            os.unlink(sock_path)
        self._srv.bind(sock_path)
        self._srv.listen(8)
        self._srv.settimeout(0.1)
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def _loop(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self._srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                conn.settimeout(1.0)
                raw = conn.recv(1024).decode("utf-8", errors="ignore").strip()
                if not raw:
                    continue
                msg = json.loads(raw)
                self.received.append(msg)
                cmd = msg.get("cmd")
                if cmd == "PING":
                    resp = {"status": "ok", "msg": "PONG"}
                elif cmd == "SET_MODE":
                    self.auto_mode = 1 if int(msg.get("auto_mode", 0)) else 0
                    resp = {
                        "status": "ok",
                        "cmd": "SET_MODE",
                        "auto_mode": self.auto_mode,
                        "motor_state": self.motor_state,
                        "esp_connected": self.esp_connected,
                    }
                elif cmd == "SET_MOTOR":
                    self.auto_mode = 1 if int(msg.get("auto_mode", 0)) else 0
                    self.motor_state = 1 if int(msg.get("motor_state", 0)) else 0
                    resp = {
                        "status": "ok",
                        "cmd": "SET_MOTOR",
                        "auto_mode": self.auto_mode,
                        "motor_state": self.motor_state,
                        "esp_connected": self.esp_connected,
                    }
                else:
                    resp = {"status": "error", "msg": "Unknown ctrl command"}
                conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))

    def close(self) -> None:
        self._stop.set()
        try:
            self._srv.close()
        except OSError:
            pass
        self._thread.join(timeout=1.0)
        if os.path.exists(self.sock_path):
            os.unlink(self.sock_path)


class FakeUnixDgramServer:
    """Minimal fake AF_UNIX SOCK_DGRAM server mimicking ce224_hmi /run/ce224/hmi.sock."""

    def __init__(self, sock_path: str):
        self.sock_path = sock_path
        self.messages: list[str] = []
        self._stop = threading.Event()
        self._srv = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        if os.path.exists(sock_path):
            os.unlink(sock_path)
        self._srv.bind(sock_path)
        self._srv.settimeout(0.1)
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def _loop(self) -> None:
        while not self._stop.is_set():
            try:
                data = self._srv.recv(256)
            except socket.timeout:
                continue
            except OSError:
                break
            if data:
                self.messages.append(data.decode("utf-8", errors="ignore"))

    def close(self) -> None:
        self._stop.set()
        try:
            self._srv.close()
        except OSError:
            pass
        self._thread.join(timeout=1.0)
        if os.path.exists(self.sock_path):
            os.unlink(self.sock_path)


class TestCe224WebFlask(unittest.TestCase):
    def setUp(self) -> None:
        self.tmpdir = tempfile.TemporaryDirectory(prefix="ce224_web_test_")
        root = Path(self.tmpdir.name)
        self.db_path = str(root / "sensor_data.db")
        self.live_path = str(root / "live_state.json")
        self.ctrl_sock = str(root / "ctrl.sock")
        self.db_sock = str(root / "db.sock")
        self.hmi_sock = str(root / "hmi.sock")

        _seed_test_db(self.db_path)
        self._write_live_state(
            {
                "temperature": 27.5,
                "air_humidity": 64.0,
                "soil_humidity": 52.0,
                "face_state": 1,
                "motor_state": 0,
                "auto_mode": 0,
                "sensor_flags": 13,
                "fault_code": 0,
                "esp_connected": True,
                "sensor_valid": True,
                "esp_rx_count": 42,
                "sensor_epoch_ms": int(time.time() * 1000),
                "sensor_mono_ms": int(time.monotonic() * 1000),
                "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S"),
                "status": "OK",
            }
        )

        self.has_af_unix = hasattr(socket, "AF_UNIX")
        self.fake_ctrl = FakeUnixCtrlServer(self.ctrl_sock) if self.has_af_unix else None
        self.fake_hmi = FakeUnixDgramServer(self.hmi_sock) if self.has_af_unix else None

        cfg = WebConfig(
            db_path=self.db_path,
            live_json_path=self.live_path,
            ctrl_sock_path=self.ctrl_sock,
            db_sock_path=self.db_sock,
            hmi_sock_path=self.hmi_sock,
        )
        self.app = create_app(cfg)
        self.app.config["TESTING"] = True
        self.client = self.app.test_client()

    def tearDown(self) -> None:
        if self.fake_ctrl:
            self.fake_ctrl.close()
        if self.fake_hmi:
            self.fake_hmi.close()
        self.tmpdir.cleanup()

    def _write_live_state(self, payload: dict) -> None:
        Path(self.live_path).write_text(json.dumps(payload), encoding="utf-8")

    # ---- HTML & Security Headers ----
    def test_index_serves_html_with_security_headers(self) -> None:
        res = self.client.get("/")
        self.assertEqual(res.status_code, 200)
        self.assertIn("text/html", res.content_type)
        self.assertEqual(res.headers.get("X-Frame-Options"), "DENY")
        self.assertEqual(res.headers.get("X-Content-Type-Options"), "nosniff")
        csp = res.headers.get("Content-Security-Policy", "")
        self.assertIn("default-src 'self'", csp)
        self.assertNotIn("unsafe-inline", csp)

    # ---- Health & Live Telemetry ----
    def test_live_returns_current_telemetry_and_labels(self) -> None:
        res = self.client.get("/api/live")
        self.assertEqual(res.status_code, 200)
        body = res.get_json()
        self.assertTrue(body["ok"])
        data = body["data"]
        self.assertAlmostEqual(data["temperature"], 27.5)
        self.assertAlmostEqual(data["soil_humidity"], 52.0)
        self.assertFalse(data["stale"])
        self.assertEqual(data["face_key"], "NORMAL")
        self.assertEqual(res.headers.get("Cache-Control"), "no-store")

    def test_live_detects_stale_esp32_when_offline_flag_set(self) -> None:
        self._write_live_state(
            {
                "temperature": 25.0,
                "air_humidity": 60.0,
                "soil_humidity": 45.0,
                "face_state": 4,
                "motor_state": 0,
                "auto_mode": 0,
                "sensor_flags": 11,
                "fault_code": 6,
                "esp_connected": False,
                "sensor_valid": True,
                "esp_rx_count": 7,
                "sensor_epoch_ms": int((time.time() - 40) * 1000),
                "sensor_mono_ms": 1000,
                "timestamp": "2026-11-30T08:00:00",
                "status": "MAT KET NOI ESP32",
            }
        )
        res = self.client.get("/api/live")
        data = res.get_json()["data"]
        self.assertTrue(data["stale"])
        self.assertEqual(data["face_key"], "FAULT")
        self.assertIn("ESP32", data["fault_label"])

    def test_live_handles_missing_tmpfs_file_gracefully(self) -> None:
        os.unlink(self.live_path)
        res = self.client.get("/api/live")
        self.assertEqual(res.status_code, 200)
        body = res.get_json()
        self.assertTrue(body["ok"])
        self.assertFalse(body["data"]["available"])
        self.assertTrue(body["data"]["stale"])

    # ---- Direct Control Plane (ctrl.sock) ----
    def test_control_mode_switches_auto_and_manual_via_ctrl_sock(self) -> None:
        if not self.has_af_unix:
            self.skipTest("AF_UNIX not supported on this platform")
        res = self.client.post("/api/control/mode", json={"auto_mode": 1})
        self.assertEqual(res.status_code, 200)
        body = res.get_json()
        self.assertTrue(body["ok"])
        self.assertEqual(body["data"]["auto_mode"], 1)
        self.assertEqual(self.fake_ctrl.auto_mode, 1)
        self.assertEqual(self.fake_ctrl.received[-1]["source"], "WEB")

    def test_control_motor_toggles_pump_and_forces_manual(self) -> None:
        if not self.has_af_unix:
            self.skipTest("AF_UNIX not supported on this platform")
        self.fake_ctrl.auto_mode = 1
        res = self.client.post("/api/control/motor", json={"motor_state": 1})
        self.assertEqual(res.status_code, 200)
        body = res.get_json()
        self.assertTrue(body["ok"])
        self.assertEqual(body["data"]["motor_state"], 1)
        self.assertEqual(body["data"]["auto_mode"], 0)

    def test_emergency_stop_turns_pump_off_and_manual(self) -> None:
        if not self.has_af_unix:
            self.skipTest("AF_UNIX not supported on this platform")
        self.fake_ctrl.auto_mode = 1
        self.fake_ctrl.motor_state = 1
        res = self.client.post("/api/control/emergency-stop", json={})
        self.assertEqual(res.status_code, 200)
        self.assertEqual(self.fake_ctrl.motor_state, 0)
        self.assertEqual(self.fake_ctrl.auto_mode, 0)

    def test_control_rejects_invalid_payload_with_422_envelope(self) -> None:
        res = self.client.post("/api/control/mode", json={"mode": "TURBO"})
        self.assertEqual(res.status_code, 422)
        body = res.get_json()
        self.assertFalse(body["ok"])
        self.assertEqual(body["error"]["code"], "VALIDATION_ERROR")

    def test_control_rejects_cross_origin_csrf(self) -> None:
        res = self.client.post(
            "/api/control/motor",
            json={"motor_state": 1},
            headers={"Origin": "https://evil.example"},
        )
        self.assertEqual(res.status_code, 403)
        self.assertEqual(res.get_json()["error"]["code"], "CSRF_REJECTED")

    def test_control_returns_503_when_ctrl_sock_unavailable(self) -> None:
        if not self.has_af_unix:
            self.skipTest("AF_UNIX not supported on this platform")
        self.fake_ctrl.close()
        self.fake_ctrl = None
        res = self.client.post("/api/control/motor", json={"motor_state": 0})
        self.assertEqual(res.status_code, 503)
        self.assertEqual(res.get_json()["error"]["code"], "IPC_UNAVAILABLE")

    # ---- Virtual LCD Remote Button Injection ----
    def test_hmi_button_injects_valid_key_and_rejects_invalid(self) -> None:
        if not self.has_af_unix:
            self.skipTest("AF_UNIX not supported on this platform")
        ok_res = self.client.post("/api/hmi/button", json={"button": "OK"})
        self.assertEqual(ok_res.status_code, 200)
        time.sleep(0.05)
        self.assertIn("BTN OK", self.fake_hmi.messages)

        bad_res = self.client.post("/api/hmi/button", json={"button": "POWEROFF"})
        self.assertEqual(bad_res.status_code, 422)

    # ---- Charts & SQLite History ----
    def test_charts_time_and_days_return_series_and_stats(self) -> None:
        res = self.client.get("/api/charts?metric=soil_humidity&rangeMode=DAYS&days=1")
        self.assertEqual(res.status_code, 200)
        body = res.get_json()
        self.assertTrue(body["ok"])
        self.assertEqual(body["data"]["count"], 4)
        self.assertAlmostEqual(body["data"]["stats"]["min"], 22.0)
        self.assertAlmostEqual(body["data"]["stats"]["max"], 62.0)

        res_all = self.client.get("/api/charts?metric=all&rangeMode=TIME&startTime=00:00:00")
        self.assertEqual(res_all.status_code, 200)
        self.assertIn("temperature", res_all.get_json()["data"]["series"])
        self.assertIn("soil_humidity", res_all.get_json()["data"]["series"])

    def test_db_overview_readings_and_watering_pagination(self) -> None:
        ov = self.client.get("/api/db/overview").get_json()["data"]
        self.assertEqual(ov["sensor_readings_count"], 4)
        self.assertEqual(ov["watering_log_count"], 2)

        pg = self.client.get("/api/db/readings?page=1&pageSize=2&sortOrder=desc").get_json()
        self.assertEqual(len(pg["data"]), 2)
        self.assertEqual(pg["pagination"]["totalItems"], 4)
        self.assertEqual(pg["pagination"]["totalPages"], 2)

        wl = self.client.get("/api/db/watering-log?mode=AUTO").get_json()
        self.assertEqual(len(wl["data"]), 1)
        self.assertEqual(wl["data"][0]["duration_sec"], 45)

    def test_csv_export_neutralizes_formula_injection(self) -> None:
        res = self.client.get("/api/db/export?table=watering_log")
        self.assertEqual(res.status_code, 200)
        self.assertIn("text/csv", res.content_type)
        text = res.get_data(as_text=True)
        self.assertIn("'=WEB+1", text)

    # ---- Safe Read-Only SQL Explorer ----
    def test_sql_explorer_allows_select_and_blocks_mutations(self) -> None:
        ok = self.client.post(
            "/api/db/query",
            json={"sql": "SELECT COUNT(*) AS cnt FROM sensor_readings"},
        )
        self.assertEqual(ok.status_code, 200)
        self.assertEqual(ok.get_json()["data"]["rows"][0][0], 4)

        for hostile_sql in [
            "DROP TABLE sensor_readings",
            "DELETE FROM watering_log",
            "INSERT INTO watering_log (start_time, mode) VALUES ('x', 'AUTO')",
            "SELECT 1; DROP TABLE sensor_readings",
            "ATTACH DATABASE '/tmp/pwn.db' AS pwn",
            "PRAGMA writable_schema = ON",
        ]:
            res = self.client.post("/api/db/query", json={"sql": hostile_sql})
            self.assertIn(
                res.status_code,
                (400, 403, 422),
                f"Hostile SQL must be rejected: {hostile_sql}",
            )
            self.assertFalse(res.get_json()["ok"])


if __name__ == "__main__":
    unittest.main()
