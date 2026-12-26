#!/usr/bin/env python3
"""
================================================================================
FILE:        webflask_mvc/tests/test_webflask_mvc.py
MODULE:      Bộ Kiểm thử Tự động Toàn diện (Unit & Integration Tests)
VAI TRÒ:     Kiểm chứng 100% tính năng, bảo mật và tính đúng đắn OOP/MVC:
               1. Công khai (`GUEST`): `/`, `/api/health`, `/api/live`, `/api/charts`,
                  `/api/charts/image` (SVG từ SQLite và từ `chart.bin`), `/api/db/readings`.
               2. Xác thực (`Auth`): Đăng ký (chống leo thang quyền `ADMIN`), Đăng nhập
                  (PBKDF2 + Bearer Token), Hồ sơ `/api/auth/me`, Đổi mật khẩu,
                  Đăng xuất (thu hồi Token tức thì -> 401 `TOKEN_REVOKED`).
               3. Phân quyền (`RBAC`) & CRUD tài khoản (`GET/POST/PUT/DELETE /api/users*`):
                  Chặn `GUEST` (401), chặn `USER` (403), cho phép `ADMIN`, bảo vệ chống
                  tự xóa mình và chống xóa/hạ quyền Admin hoạt động cuối cùng.
               4. Điều khiển bơm (`POST/PUT /api/control/mode`, `motor`, `emergency-stop`,
                  `DELETE /api/control/override`): kiểm chứng bất biến an toàn `auto_mode=0`.
               5. HMI LCD & Giải mã nhị phân `chart.bin` 600B + phát hiện hỏng CRC32.
               6. SQLite WAL chỉ đọc: tổng quan 2 bảng, phân trang, `duration_sec`,
                  chống CSV Formula Injection (`'=WEB+1`), Read-Only SQL Explorer 5 lớp.
               7. Bảo vệ HTTP: CSRF Same-Origin (403), OWASP Security Headers, 404/405/415/422.
================================================================================
"""

from __future__ import annotations

import datetime
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import unittest

MVC_DIR = Path(__file__).resolve().parents[1]
if str(MVC_DIR) not in sys.path:
    sys.path.insert(0, str(MVC_DIR))

from app import create_app  # noqa: E402
from config import MvcConfig  # noqa: E402
from models.chart_blob_model import CHART_TOTAL_SIZE, ChartBlobDecoder  # noqa: E402
from models.ipc_gateway import LinuxUnixIpcGateway, SimulatedIpcGateway  # noqa: E402


def _seed_2_table_db(db_path: str) -> None:
    """Tạo CSDL SQLite WAL đúng 2 bảng gốc (`sensor_readings`, `watering_log`) để kiểm thử."""
    conn = sqlite3.connect(db_path)
    try:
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
        now = datetime.datetime.now().replace(second=0, microsecond=0)
        readings = [
            ((now - datetime.timedelta(minutes=40)).strftime("%Y-%m-%dT%H:%M:%S"), 24.5, 70.0, 62.0, 2),
            ((now - datetime.timedelta(minutes=30)).strftime("%Y-%m-%dT%H:%M:%S"), 26.0, 66.5, 48.0, 1),
            ((now - datetime.timedelta(minutes=20)).strftime("%Y-%m-%dT%H:%M:%S"), 36.2, 54.0, 25.0, 3),
            ((now - datetime.timedelta(minutes=10)).strftime("%Y-%m-%dT%H:%M:%S"), 28.4, 61.0, 22.0, 0),
        ]
        conn.executemany(
            "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
            "VALUES (?, ?, ?, ?, ?)",
            readings,
        )
        logs = [
            (
                (now - datetime.timedelta(minutes=25)).strftime("%Y-%m-%dT%H:%M:%S"),
                (now - datetime.timedelta(minutes=25) + datetime.timedelta(seconds=45)).strftime("%Y-%m-%dT%H:%M:%S"),
                "AUTO",
                "TCP",
                25.0,
            ),
            (
                (now - datetime.timedelta(minutes=15)).strftime("%Y-%m-%dT%H:%M:%S"),
                (now - datetime.timedelta(minutes=15) + datetime.timedelta(seconds=30)).strftime("%Y-%m-%dT%H:%M:%S"),
                "MANUAL",
                "=WEB+1",
                22.0,
            ),
        ]
        conn.executemany(
            "INSERT INTO watering_log (start_time, end_time, mode, source, trigger_humidity) "
            "VALUES (?, ?, ?, ?, ?)",
            logs,
        )
        conn.commit()
    finally:
        conn.close()


class TestCe224WebFlaskMvc(unittest.TestCase):
    """Bộ kiểm thử tích hợp cho toàn bộ hệ thống REST API OOP + MVC."""

    def setUp(self) -> None:
        self.tmpdir = tempfile.TemporaryDirectory(prefix="ce224_mvc_test_")
        root = Path(self.tmpdir.name)
        self.db_path = str(root / "sensor_data.db")
        self.live_path = str(root / "live_state.json")
        self.chart_bin_path = str(root / "chart.bin")
        self.users_store = str(root / "users.json")
        _seed_2_table_db(self.db_path)

        self.cfg = MvcConfig(
            db_path=self.db_path,
            live_json_path=self.live_path,
            chart_bin_path=self.chart_bin_path,
            ipc_mode="mock",
            auto_seed_demo_db=False,
            auth_secret="unit-test-secret-key-2026",
            users_store_path=self.users_store,
        )
        # Dùng iterations=2000 trong unit test để tăng tốc PBKDF2 mà vẫn kiểm chứng đủ luồng mật mã
        self.app = create_app(self.cfg, hash_iterations=2000)
        self.app.config["TESTING"] = True
        self.client = self.app.test_client()
        self.gateway: SimulatedIpcGateway = self.app.extensions["ce224_mvc"]["ipc_gateway"]

    def tearDown(self) -> None:
        self.tmpdir.cleanup()

    def _login(self, username: str, password: str) -> str:
        res = self.client.post(
            "/api/auth/login", json={"username": username, "password": password}
        )
        self.assertEqual(res.status_code, 200, res.get_data(as_text=True))
        return res.get_json()["data"]["access_token"]

    @staticmethod
    def _auth_header(token: str) -> dict[str, str]:
        return {"Authorization": f"Bearer {token}"}

    # ------------------------------------------------------------------
    # 1. Public / Guest & Security Headers
    # ------------------------------------------------------------------
    def test_index_returns_json_catalog_and_security_headers(self) -> None:
        res = self.client.get("/")
        self.assertEqual(res.status_code, 200)
        self.assertIn("application/json", res.content_type)
        body = res.get_json()
        self.assertTrue(body["ok"])
        self.assertEqual(body["data"]["ipc_mode"], "mock")
        self.assertGreaterEqual(len(body["data"]["endpoints"]), 20)
        self.assertEqual(res.headers.get("X-Frame-Options"), "DENY")
        self.assertEqual(res.headers.get("X-Content-Type-Options"), "nosniff")
        self.assertNotIn("unsafe-inline", res.headers.get("Content-Security-Policy", ""))

    def test_health_and_live_public_guest_access(self) -> None:
        h = self.client.get("/api/health")
        self.assertEqual(h.status_code, 200)
        self.assertEqual(h.headers.get("Cache-Control"), "no-store")
        h_data = h.get_json()["data"]
        self.assertTrue(h_data["db_ok"])
        self.assertTrue(h_data["tcp_ctrl_ok"])
        self.assertTrue(h_data["auth_ok"])

        lv = self.client.get("/api/live")
        self.assertEqual(lv.status_code, 200)
        l_data = lv.get_json()["data"]
        self.assertTrue(l_data["available"])
        self.assertIsInstance(l_data["temperature"], float)
        self.assertIsInstance(l_data["air_humidity"], float)
        self.assertIsInstance(l_data["soil_humidity"], float)

    def test_unix_gateway_live_state_stale_and_missing_file_logic(self) -> None:
        """Kiểm chứng logic đọc tmpfs & phát hiện stale >15s của LinuxUnixIpcGateway."""
        unix_gw = LinuxUnixIpcGateway(self.cfg)
        # Thiếu file -> fail-safe offline
        offline = unix_gw.read_live_state()
        self.assertFalse(offline["available"])
        self.assertTrue(offline["stale"])
        self.assertEqual(offline["face_key"], "FAULT")

        # File có cờ esp_connected=False -> phát hiện stale + fault_code=6
        Path(self.live_path).write_text(
            json.dumps(
                {
                    "temperature": 25.0,
                    "air_humidity": 60.0,
                    "soil_humidity": 45.0,
                    "face_state": 1,
                    "motor_state": 0,
                    "auto_mode": 0,
                    "sensor_flags": 11,
                    "fault_code": 0,
                    "esp_connected": False,
                    "esp_rx_count": 10,
                    "sensor_mono_ms": 1000,
                }
            ),
            encoding="utf-8",
        )
        stale_state = unix_gw.read_live_state()
        self.assertTrue(stale_state["stale"])
        self.assertEqual(stale_state["face_key"], "FAULT")
        self.assertEqual(stale_state["fault_code"], 6)

    # ------------------------------------------------------------------
    # 2. Authentication (Register, Login, Me, Password Change, Logout)
    # ------------------------------------------------------------------
    def test_register_login_change_password_and_logout_revocation(self) -> None:
        # Cố tình gửi role='ADMIN' khi tự đăng ký -> hệ thống PHẢI ép về 'USER'
        reg = self.client.post(
            "/api/auth/register",
            json={
                "username": "sv_ce224",
                "password": "Password@1",
                "full_name": "Lê Minh Quân",
                "email": "quan@uit.edu.vn",
                "role": "ADMIN",
            },
        )
        self.assertEqual(reg.status_code, 201)
        reg_user = reg.get_json()["data"]["user"]
        self.assertEqual(reg_user["role"], "USER")
        self.assertNotIn("password_hash", reg_user)
        self.assertNotIn("_password_hash", reg_user)

        # Đăng ký trùng username -> 409 USER_EXISTS
        dup = self.client.post(
            "/api/auth/register",
            json={"username": "sv_ce224", "password": "Password@1", "full_name": "Trùng"},
        )
        self.assertEqual(dup.status_code, 409)
        self.assertEqual(dup.get_json()["error"]["code"], "USER_EXISTS")

        # Đăng nhập sai mật khẩu -> 401
        bad = self.client.post(
            "/api/auth/login", json={"username": "sv_ce224", "password": "WrongPassword"}
        )
        self.assertEqual(bad.status_code, 401)

        # Đăng nhập đúng -> lấy Bearer Token và gọi /api/auth/me
        token = self._login("sv_ce224", "Password@1")
        me = self.client.get("/api/auth/me", headers=self._auth_header(token))
        self.assertEqual(me.status_code, 200)
        self.assertEqual(me.get_json()["data"]["user"]["username"], "sv_ce224")

        # Đổi mật khẩu cá nhân
        ch = self.client.put(
            "/api/auth/me/password",
            headers=self._auth_header(token),
            json={"old_password": "Password@1", "new_password": "NewPassword@2"},
        )
        self.assertEqual(ch.status_code, 200)

        # Đăng xuất -> thu hồi Token; gọi lại /api/auth/me phải bị 401 TOKEN_REVOKED
        lo = self.client.post("/api/auth/logout", headers=self._auth_header(token))
        self.assertEqual(lo.status_code, 200)
        after = self.client.get("/api/auth/me", headers=self._auth_header(token))
        self.assertEqual(after.status_code, 401)
        self.assertEqual(after.get_json()["error"]["code"], "TOKEN_REVOKED")

        # Đăng nhập lại bằng mật khẩu mới thành công
        new_token = self._login("sv_ce224", "NewPassword@2")
        self.assertTrue(len(new_token) > 20)

    # ------------------------------------------------------------------
    # 3. RBAC & Full REST CRUD /api/users (GET, POST, PUT, DELETE)
    # ------------------------------------------------------------------
    def test_users_crud_and_rbac_enforcement(self) -> None:
        # Guest (không token) -> 401
        self.assertEqual(self.client.get("/api/users").status_code, 401)

        # USER thường gọi /api/users -> 403 FORBIDDEN
        user_tok = self._login("operator", "User@123")
        forb = self.client.get("/api/users", headers=self._auth_header(user_tok))
        self.assertEqual(forb.status_code, 403)
        self.assertEqual(forb.get_json()["error"]["code"], "FORBIDDEN")

        # ADMIN thao tác đầy đủ GET -> POST -> GET(detail) -> PUT -> DELETE
        admin_tok = self._login("admin", "Admin@123")
        hdr = self._auth_header(admin_tok)

        lst = self.client.get("/api/users", headers=hdr)
        self.assertEqual(lst.status_code, 200)
        self.assertEqual(lst.get_json()["total"], 2)

        created = self.client.post(
            "/api/users",
            headers=hdr,
            json={
                "username": "kythuat01",
                "password": "TechPassword@1",
                "full_name": "Trần Văn Kỹ Thuật",
                "role": "USER",
                "email": "tech@ce224.local",
            },
        )
        self.assertEqual(created.status_code, 201)

        detail = self.client.get("/api/users/kythuat01", headers=hdr)
        self.assertEqual(detail.status_code, 200)
        self.assertEqual(detail.get_json()["data"]["full_name"], "Trần Văn Kỹ Thuật")

        updated = self.client.put(
            "/api/users/kythuat01",
            headers=hdr,
            json={"full_name": "Trần Văn Trưởng Ca", "role": "ADMIN", "is_active": True},
        )
        self.assertEqual(updated.status_code, 200)
        self.assertEqual(updated.get_json()["data"]["role"], "ADMIN")

        # Chặn tự xóa chính mình (admin)
        self_del = self.client.delete("/api/users/admin", headers=hdr)
        self.assertEqual(self_del.status_code, 400)
        self.assertEqual(self_del.get_json()["error"]["code"], "SELF_DELETE_FORBIDDEN")

        # Xóa tài khoản kythuat01 thành công
        deleted = self.client.delete("/api/users/kythuat01", headers=hdr)
        self.assertEqual(deleted.status_code, 200)
        self.assertEqual(self.client.get("/api/users/kythuat01", headers=hdr).status_code, 404)

        # Chặn hạ quyền Admin duy nhất còn lại
        demote_last = self.client.put(
            "/api/users/admin", headers=hdr, json={"role": "USER"}
        )
        self.assertEqual(demote_last.status_code, 400)
        self.assertEqual(demote_last.get_json()["error"]["code"], "LAST_ADMIN_PROTECTED")

    # ------------------------------------------------------------------
    # 4. Pump Control Plane (POST/PUT/DELETE) & Safety Invariants
    # ------------------------------------------------------------------
    def test_control_plane_safety_invariants_and_verbs(self) -> None:
        # Không đăng nhập -> bị chặn 401
        self.assertEqual(
            self.client.post("/api/control/motor", json={"motor_state": 1}).status_code, 401
        )

        user_tok = self._login("operator", "User@123")
        hdr = self._auth_header(user_tok)

        # PUT /api/control/mode -> AUTO
        m = self.client.put("/api/control/mode", headers=hdr, json={"mode": "AUTO"})
        self.assertEqual(m.status_code, 200)
        self.assertEqual(m.get_json()["data"]["auto_mode"], 1)

        # PUT /api/control/motor -> bật bơm PHẢI tự ép auto_mode=0 (MANUAL)
        p = self.client.put("/api/control/motor", headers=hdr, json={"motor_state": 1})
        self.assertEqual(p.status_code, 200)
        p_data = p.get_json()["data"]
        self.assertEqual(p_data["motor_state"], 1)
        self.assertEqual(p_data["auto_mode"], 0)
        self.assertEqual(p_data["actor"], "operator")

        # GET /api/control/state xác nhận đồng bộ trạng thái
        st = self.client.get("/api/control/state", headers=hdr)
        self.assertEqual(st.status_code, 200)
        self.assertEqual(st.get_json()["data"]["motor_state"], 1)
        self.assertEqual(st.get_json()["data"]["mode"], "MANUAL")

        # POST /api/control/emergency-stop -> tắt bơm tức thì, auto_mode=0
        es = self.client.post("/api/control/emergency-stop", headers=hdr)
        self.assertEqual(es.status_code, 200)
        self.assertEqual(es.get_json()["data"]["motor_state"], 0)
        self.assertEqual(es.get_json()["data"]["auto_mode"], 0)

        # DELETE /api/control/override -> tắt bơm & trả về AUTO
        clr = self.client.delete("/api/control/override", headers=hdr)
        self.assertEqual(clr.status_code, 200)
        self.assertEqual(clr.get_json()["data"]["auto_mode"], 1)
        self.assertEqual(clr.get_json()["data"]["motor_state"], 0)

        # Kiểm tra CSRF Same-Origin trên POST điều khiển
        csrf = self.client.post(
            "/api/control/motor",
            headers={**hdr, "Origin": "https://evil.example"},
            json={"motor_state": 1},
        )
        self.assertEqual(csrf.status_code, 403)
        self.assertEqual(csrf.get_json()["error"]["code"], "CSRF_REJECTED")

    # ------------------------------------------------------------------
    # 5. HMI LCD Buttons, Chart Sync & Binary chart.bin (600B + CRC32)
    # ------------------------------------------------------------------
    def test_hmi_buttons_chart_sync_and_binary_chart_bin_crc32(self) -> None:
        user_tok = self._login("operator", "User@123")
        hdr = self._auth_header(user_tok)

        ok_btn = self.client.post("/api/hmi/button", headers=hdr, json={"button": "OK"})
        self.assertEqual(ok_btn.status_code, 200)
        self.assertIn("BTN OK", self.gateway.received_buttons)

        bad_btn = self.client.post("/api/hmi/button", headers=hdr, json={"button": "REBOOT"})
        self.assertEqual(bad_btn.status_code, 422)

        sync = self.client.post(
            "/api/hmi/chart-sync",
            headers=hdr,
            json={"metric": "temperature", "range_mode": "DAYS", "value": "1"},
        )
        self.assertEqual(sync.status_code, 200)

        blob_res = self.client.get("/api/hmi/chart-bin", headers=hdr)
        self.assertEqual(blob_res.status_code, 200)
        blob = blob_res.get_json()["data"]
        self.assertEqual(blob["abi_bytes"], CHART_TOTAL_SIZE)
        self.assertTrue(blob["crc_valid"])
        self.assertEqual(blob["metric"], "temperature")

        # Kiểm tra bộ giải mã phát hiện sửa đổi 1 bit (hỏng CRC32)
        packed = bytearray(
            ChartBlobDecoder.pack(
                chart_seq=9,
                chart_type=2,
                chart_status=2,
                chart_date="Test CRC",
                values=[40.0, 42.0],
                x_ticks=["08:00", "09:00", "", "", "", ""],
            )
        )
        packed[100] ^= 0xFF
        with self.assertRaises(ValueError):
            ChartBlobDecoder.decode_bytes(bytes(packed))

    # ------------------------------------------------------------------
    # 6. Charts (JSON + SVG Image), SQLite WAL 2 bảng, CSV & 5-Layer SQL
    # ------------------------------------------------------------------
    def test_charts_json_and_svg_images_from_db_and_chart_bin(self) -> None:
        # Biểu đồ JSON số liệu
        j = self.client.get("/api/charts?metric=soil_humidity&rangeMode=DAYS&days=1")
        self.assertEqual(j.status_code, 200)
        j_data = j.get_json()["data"]
        self.assertEqual(j_data["count"], 4)
        self.assertAlmostEqual(j_data["stats"]["min"], 22.0)
        self.assertAlmostEqual(j_data["stats"]["max"], 62.0)

        # Biểu đồ dạng ảnh SVG vẽ từ bảng sensor_readings (đơn đại lượng & tổng hợp 3 kênh)
        svg_db = self.client.get("/api/charts/image?source=db&metric=all&rangeMode=DAYS&days=1")
        self.assertEqual(svg_db.status_code, 200)
        self.assertIn("image/svg+xml", svg_db.content_type)
        svg_text = svg_db.get_data(as_text=True)
        self.assertIn("<svg", svg_text)
        self.assertIn("<polyline", svg_text)
        self.assertIn("Nhiệt độ", svg_text)

        # Biểu đồ dạng ảnh SVG vẽ trực tiếp từ chart.bin 600B
        svg_bin = self.client.get("/api/charts/image?source=chart_bin")
        self.assertEqual(svg_bin.status_code, 200)
        self.assertIn("image/svg+xml", svg_bin.content_type)
        self.assertIn("chart.bin (600B CRC32)", svg_bin.get_data(as_text=True))

    def test_db_overview_pagination_csv_guard_and_5_layer_sql_explorer(self) -> None:
        user_tok = self._login("operator", "User@123")
        admin_tok = self._login("admin", "Admin@123")

        # Overview xác nhận giữ nguyên đúng 2 bảng gốc
        ov = self.client.get("/api/db/overview", headers=self._auth_header(user_tok))
        self.assertEqual(ov.status_code, 200)
        ov_data = ov.get_json()["data"]
        table_names = [t["name"] for t in ov_data["tables"]]
        self.assertEqual(table_names, ["sensor_readings", "watering_log"])
        self.assertEqual(ov_data["sensor_readings_count"], 4)
        self.assertEqual(ov_data["watering_log_count"], 2)

        # Readings phân trang công khai (GUEST)
        pg = self.client.get("/api/db/readings?page=1&pageSize=2&sortOrder=desc").get_json()
        self.assertEqual(len(pg["data"]), 2)
        self.assertEqual(pg["pagination"]["totalItems"], 4)

        # Watering log có tính duration_sec
        wl = self.client.get(
            "/api/db/watering-log?mode=AUTO", headers=self._auth_header(user_tok)
        ).get_json()
        self.assertEqual(len(wl["data"]), 1)
        self.assertEqual(wl["data"][0]["duration_sec"], 45)

        # CSV export vô hiệu hóa Formula Injection (`=WEB+1` -> `'=WEB+1`)
        csv_res = self.client.get(
            "/api/db/export?table=watering_log", headers=self._auth_header(user_tok)
        )
        self.assertEqual(csv_res.status_code, 200)
        self.assertIn("text/csv", csv_res.content_type)
        self.assertIn("'=WEB+1", csv_res.get_data(as_text=True))

        # SQL Explorer: USER thường bị chặn 403 FORBIDDEN (RBAC)
        user_sql = self.client.post(
            "/api/db/query",
            headers=self._auth_header(user_tok),
            json={"sql": "SELECT 1"},
        )
        self.assertEqual(user_sql.status_code, 403)

        # SQL Explorer: ADMIN chạy SELECT hợp lệ -> 200
        ok_sql = self.client.post(
            "/api/db/query",
            headers=self._auth_header(admin_tok),
            json={"sql": "SELECT COUNT(*) AS cnt FROM sensor_readings"},
        )
        self.assertEqual(ok_sql.status_code, 200)
        self.assertEqual(ok_sql.get_json()["data"]["rows"][0][0], 4)

        # SQL Explorer: Chặn mọi câu lệnh phá hoại qua 5 lớp bảo vệ
        for hostile_sql in [
            "DROP TABLE sensor_readings",
            "DELETE FROM watering_log",
            "INSERT INTO watering_log (start_time, mode) VALUES ('x', 'AUTO')",
            "SELECT 1; DROP TABLE sensor_readings",
            "ATTACH DATABASE '/tmp/pwn.db' AS pwn",
            "PRAGMA writable_schema = ON",
        ]:
            res = self.client.post(
                "/api/db/query",
                headers=self._auth_header(admin_tok),
                json={"sql": hostile_sql},
            )
            self.assertIn(res.status_code, (400, 403, 422), f"Must block: {hostile_sql}")
            self.assertFalse(res.get_json()["ok"])


if __name__ == "__main__":
    unittest.main()
