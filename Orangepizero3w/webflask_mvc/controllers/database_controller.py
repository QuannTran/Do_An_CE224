"""
================================================================================
FILE:        webflask_mvc/controllers/database_controller.py
MODULE:      Controller Biểu đồ (JSON & Ảnh SVG), Lịch sử SQLite WAL & SQL Explorer
VAI TRÒ:     Phục vụ toàn bộ 7 API truy vấn 2 bảng SQLite chỉ đọc (`sensor_readings`,
             `watering_log`) và kết xuất biểu đồ dạng số lẫn dạng ảnh hiển thị trực
             tiếp trên Postman:
               1. `GET  /api/charts`          (GUEST)      -> Số liệu chuỗi thời gian JSON
               2. `GET  /api/charts/image`    (GUEST)      -> Biểu đồ ảnh SVG (từ SQLite hoặc `chart.bin`)
               3. `GET  /api/db/overview`     (USER/ADMIN) -> Thống kê dung lượng WAL & 2 bảng gốc
               4. `GET  /api/db/readings`     (GUEST)      -> Phân trang `sensor_readings`
               5. `GET  /api/db/watering-log` (USER/ADMIN) -> Phân trang `watering_log` + `duration_sec`
               6. `GET  /api/db/export`       (USER/ADMIN) -> Tải tệp CSV an toàn (CsvApiView)
               7. `POST /api/db/query`        (ADMIN)      -> SQL Explorer 5 lớp bảo vệ + rate-limit riêng
================================================================================
"""

from __future__ import annotations

from flask import Blueprint, Response, request

from controllers.base_controller import BaseController
from middlewares.auth_middleware import AuthMiddleware
from middlewares.security import SlidingWindowRateLimiter
from models.ipc_gateway import BaseIpcGateway
from models.sensor_model import SensorDatabaseRepository, SqlQueryError
from views.chart_image_view import ChartSvgView
from views.csv_view import CsvApiView
from views.json_view import JsonApiView


class DatabaseController(BaseController):
    """Controller điều phối biểu đồ số/ảnh, truy vấn lịch sử SQLite WAL và SQL Explorer."""

    def __init__(
        self,
        sensor_repo: SensorDatabaseRepository,
        ipc_gateway: BaseIpcGateway,
        auth_middleware: AuthMiddleware,
        sql_limiter: SlidingWindowRateLimiter,
        json_view: JsonApiView,
        csv_view: CsvApiView,
        chart_svg_view: ChartSvgView,
    ):
        super().__init__(json_view)
        self._repo = sensor_repo
        self._ipc = ipc_gateway
        self._auth = auth_middleware
        self._sql_limiter = sql_limiter
        self._csv_view = csv_view
        self._chart_svg_view = chart_svg_view

    def build_blueprint(self) -> Blueprint:
        bp = Blueprint("database_controller", __name__, url_prefix="/api")

        @bp.get("/charts")
        def api_charts() -> tuple[Response, int]:
            """`GET /api/charts` — Chuỗi số liệu cảm biến (nhiệt độ, ẩm KK, ẩm đất hoặc `all`)."""
            metric = request.args.get("metric", "soil_humidity").strip()
            range_mode = request.args.get("rangeMode", "DAYS").strip()
            start_time = request.args.get("startTime", "00:00:00").strip()
            try:
                days = int(request.args.get("days", "1"))
                max_points = int(request.args.get("maxPoints", "180"))
                data = self._repo.get_charts(
                    metric=metric,
                    range_mode=range_mode,
                    start_time=start_time,
                    days=days,
                    max_points=max_points,
                )
                return self._view.ok(data)
            except ValueError as exc:
                return self._view.error("VALIDATION_ERROR", str(exc), 422)
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        @bp.get("/charts/image")
        def api_charts_image() -> Response | tuple[Response, int]:
            """
            `GET /api/charts/image` — Kết xuất trực tiếp **biểu đồ dạng ảnh SVG** (`image/svg+xml`).

            Hỗ trợ 2 nguồn dữ liệu qua tham số `?source=`:
              - `source=db` (mặc định): Vẽ từ bảng `sensor_readings` trong `sensor_data.db`
                với đủ tùy chọn `metric` (`temperature`/`air_humidity`/`soil_humidity`/`all`),
                `rangeMode`, `startTime`, `days`, `maxPoints`.
              - `source=chart_bin`: Giải mã trực tiếp tệp nhị phân 600 byte `/run/ce224/chart.bin`
                mà `Database_manager.py` đã vẽ cho LCD và xuất thành ảnh biểu đồ xem ngay trên Postman!
            """
            source = request.args.get("source", "db").strip().lower()
            if source not in ("db", "chart_bin"):
                return self._view.error("VALIDATION_ERROR", "source phải là 'db' hoặc 'chart_bin'.", 422)

            if source == "chart_bin":
                try:
                    blob = self._ipc.read_chart_blob()
                    return self._chart_svg_view.render(blob.to_dict())
                except FileNotFoundError:
                    return self._view.error(
                        "CHART_BIN_UNAVAILABLE",
                        "Chưa có tệp /run/ce224/chart.bin để vẽ ảnh biểu đồ.",
                        503,
                    )
                except ValueError as exc:
                    return self._view.error("CHART_BIN_CORRUPT", str(exc), 422)

            metric = request.args.get("metric", "soil_humidity").strip()
            range_mode = request.args.get("rangeMode", "DAYS").strip()
            start_time = request.args.get("startTime", "00:00:00").strip()
            try:
                days = int(request.args.get("days", "1"))
                max_points = int(request.args.get("maxPoints", "180"))
                chart_data = self._repo.get_charts(
                    metric=metric,
                    range_mode=range_mode,
                    start_time=start_time,
                    days=days,
                    max_points=max_points,
                )
                return self._chart_svg_view.render(chart_data)
            except ValueError as exc:
                return self._view.error("VALIDATION_ERROR", str(exc), 422)
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        @bp.get("/db/overview")
        @self._auth.require_auth()
        def api_db_overview() -> tuple[Response, int]:
            """`GET /api/db/overview` — Thống kê dung lượng WAL, số bản ghi và DDL 2 bảng gốc."""
            try:
                return self._view.ok(self._repo.get_overview())
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        @bp.get("/db/readings")
        def api_db_readings() -> tuple[Response, int]:
            """`GET /api/db/readings` — Phân trang bảng `sensor_readings` kèm bộ lọc ngày & `faceState`."""
            try:
                page = int(request.args.get("page", "1"))
                page_size = int(request.args.get("pageSize", "20"))
                face_raw = request.args.get("faceState")
                face_state = int(face_raw) if face_raw not in (None, "") else None
                res = self._repo.list_readings(
                    page=page,
                    page_size=page_size,
                    date_from=request.args.get("from") or None,
                    date_to=request.args.get("to") or None,
                    face_state=face_state,
                    sort_order=request.args.get("sortOrder", "desc"),
                )
                return self._view.paginated(res["data"], res["pagination"])
            except ValueError as exc:
                return self._view.error("VALIDATION_ERROR", str(exc), 422)
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        @bp.get("/db/watering-log")
        @self._auth.require_auth()
        def api_db_watering_log() -> tuple[Response, int]:
            """`GET /api/db/watering-log` — Phân trang nhật ký bật/tắt máy bơm kèm `duration_sec`."""
            try:
                page = int(request.args.get("page", "1"))
                page_size = int(request.args.get("pageSize", "20"))
                res = self._repo.list_watering_log(
                    page=page,
                    page_size=page_size,
                    mode=request.args.get("mode") or None,
                    source=request.args.get("source") or None,
                    sort_order=request.args.get("sortOrder", "desc"),
                )
                return self._view.paginated(res["data"], res["pagination"])
            except ValueError as exc:
                return self._view.error("VALIDATION_ERROR", str(exc), 422)
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        @bp.get("/db/export")
        @self._auth.require_auth()
        def api_db_export() -> Response | tuple[Response, int]:
            """`GET /api/db/export` — Xuất tệp CSV an toàn (vô hiệu hóa CSV Formula Injection)."""
            table = request.args.get("table", "sensor_readings").strip()
            try:
                limit = int(request.args.get("limit", "10000"))
                payload = self._repo.export_csv(table, limit=limit)
            except ValueError as exc:
                return self._view.error("VALIDATION_ERROR", str(exc), 422)
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)
            return self._csv_view.render(payload)

        @bp.post("/db/query")
        @self._auth.require_admin()
        def api_db_query() -> tuple[Response, int]:
            """
            `POST /api/db/query` — Read-Only SQL Explorer 5 lớp bảo vệ (chỉ dành cho `ADMIN`).

            Kết hợp 2 tầng phòng thủ: phân quyền RBAC (`@require_admin`) + giới hạn
            tần suất riêng (`25 req / 10s`) + 5 lớp khóa chỉ đọc trong `SensorDatabaseRepository`.
            """
            if not self._sql_limiter.allow(self._client_ip()):
                return self._view.error(
                    "RATE_LIMITED", "Quá nhiều truy vấn SQL liên tiếp, vui lòng chờ.", 429
                )

            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            sql = body.get("sql")
            if not isinstance(sql, str):
                return self._view.error("VALIDATION_ERROR", "Trường 'sql' phải là chuỗi ký tự.", 422)

            try:
                result = self._repo.execute_readonly_sql(sql)
                return self._view.ok(result)
            except SqlQueryError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)
            except FileNotFoundError:
                return self._view.error("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        return bp
