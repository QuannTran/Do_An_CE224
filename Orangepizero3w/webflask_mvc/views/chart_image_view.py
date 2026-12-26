"""
================================================================================
FILE:        webflask_mvc/views/chart_image_view.py
MODULE:      Tầng View kết xuất Biểu đồ dạng Ảnh SVG sắc nét (Zero-Dependency)
VAI TRÒ:     Vẽ biểu đồ chuỗi thời gian cảm biến (Nhiệt độ, Độ ẩm không khí,
             Độ ẩm đất) từ dữ liệu bảng `sensor_readings` HOẶC từ tệp nhị phân
             600 byte `/run/ce224/chart.bin` do `Database_manager.py` tạo ra,
             trả về `image/svg+xml` hiển thị trực tiếp ngay trên Postman Preview!

ƯU ĐIỂM KỸ THUẬT CHO HỆ NHÚNG & POSTMAN:
  - Thuần 100% thư viện chuẩn Python (KHÔNG cần cài `matplotlib` / `numpy` /
    `Pillow` nặng >150 MB trên Orange Pi Zero 3W giới hạn `MemoryMax=128M`).
  - Mọi nhãn văn bản đều đi qua `html.escape()` chống SVG/XML injection.
  - Tự động tính thang đo trục Y (có biên đệm 10%), vẽ lưới tọa độ, đường biểu
    đồ đa màu rõ ràng, thẻ thống kê Min/Avg/Max/Last và 6 mốc trục X.
================================================================================
"""

from __future__ import annotations

from html import escape
from typing import Any

from flask import Response

from views.base_view import BaseApiView


# Bảng màu phân biệt rõ ràng cho 3 đại lượng cảm biến CE224
METRIC_COLORS: dict[str, str] = {
    "temperature": "#e74c3c",     # Đỏ san hô cho Nhiệt độ (°C)
    "air_humidity": "#2980b9",    # Xanh dương cho Độ ẩm không khí (%)
    "soil_humidity": "#27ae60",   # Xanh lá cho Độ ẩm đất (%)
}

METRIC_LABELS: dict[str, tuple[str, str]] = {
    "temperature": ("Nhiệt độ", "°C"),
    "air_humidity": ("Độ ẩm không khí", "%"),
    "soil_humidity": ("Độ ẩm đất", "%"),
}


class ChartSvgView(BaseApiView):
    """Lớp View chuyển dữ liệu biểu đồ (từ SQLite hoặc `chart.bin`) sang ảnh `image/svg+xml`."""

    WIDTH = 860
    HEIGHT = 400
    PAD_LEFT = 68
    PAD_RIGHT = 28
    PAD_TOP = 72
    PAD_BOTTOM = 58

    def render(self, payload: dict[str, Any], status: int = 200) -> Response:
        """Nhận dict dữ liệu biểu đồ đã chuẩn hóa và trả về `Response` ảnh SVG."""
        svg_text = self.build_svg(payload)
        return Response(
            svg_text,
            status=status,
            mimetype="image/svg+xml; charset=utf-8",
            headers={"Cache-Control": "no-store"},
        )

    def build_svg(self, data: dict[str, Any]) -> str:
        """Tạo chuỗi XML SVG hoàn chỉnh cho cả chế độ đơn đại lượng lẫn `metric=all`."""
        metric = str(data.get("metric", "soil_humidity"))
        range_label = str(data.get("rangeLabel", ""))
        source_tag = "chart.bin (600B CRC32)" if data.get("source") == "chart_bin" else "SQLite sensor_readings"

        plot_w = self.WIDTH - self.PAD_LEFT - self.PAD_RIGHT
        plot_h = self.HEIGHT - self.PAD_TOP - self.PAD_BOTTOM

        # Chuẩn hóa tập các đường cần vẽ: danh sách (key, label, unit, color, values)
        series_list: list[tuple[str, str, str, str, list[float]]] = []
        if metric == "all" and isinstance(data.get("series"), dict):
            title = "Biểu đồ tổng hợp cảm biến môi trường (CE224)"
            for key in ("temperature", "air_humidity", "soil_humidity"):
                vals = [float(v) for v in data["series"].get(key, [])]
                lbl, unit = METRIC_LABELS[key]
                series_list.append((key, lbl, unit, METRIC_COLORS[key], vals))
        else:
            lbl, unit = METRIC_LABELS.get(metric, (str(data.get("label", metric)), str(data.get("unit", ""))))
            color = METRIC_COLORS.get(metric, "#27ae60")
            vals = [float(v) for v in data.get("values", [])]
            title = f"Biểu đồ {lbl} ({unit})"
            series_list.append((metric, lbl, unit, color, vals))

        all_vals = [v for _, _, _, _, vals in series_list for v in vals]
        has_data = len(all_vals) > 0

        # Tính biên trục Y có đệm trên/dưới để đường biểu đồ không dính sát viền
        if has_data:
            raw_min = min(all_vals)
            raw_max = max(all_vals)
            span = max(1.0, raw_max - raw_min)
            y_min = raw_min - span * 0.12
            y_max = raw_max + span * 0.12
        else:
            y_min, y_max = 0.0, 100.0

        def map_x(idx: int, total: int) -> float:
            if total <= 1:
                return self.PAD_LEFT + plot_w / 2.0
            return self.PAD_LEFT + (idx / float(total - 1)) * plot_w

        def map_y(val: float) -> float:
            ratio = (val - y_min) / max(1e-6, (y_max - y_min))
            return self.PAD_TOP + (1.0 - ratio) * plot_h

        # Dựng các đường lưới ngang & nhãn trục Y (5 mức chia đều)
        grid_parts: list[str] = []
        for step_i in range(5):
            frac = step_i / 4.0
            val = y_min + frac * (y_max - y_min)
            yy = self.PAD_TOP + (1.0 - frac) * plot_h
            grid_parts.append(
                f'<line x1="{self.PAD_LEFT}" y1="{yy:.1f}" x2="{self.WIDTH - self.PAD_RIGHT}" '
                f'y2="{yy:.1f}" stroke="#e2e8f0" stroke-width="1" stroke-dasharray="4,4"/>'
            )
            grid_parts.append(
                f'<text x="{self.PAD_LEFT - 10}" y="{yy + 4:.1f}" text-anchor="end" '
                f'font-size="11" fill="#475569">{val:.1f}</text>'
            )

        # Dựng 6 nhãn thời gian dọc trục X từ x_ticks (chart.bin) hoặc timestamps (SQLite)
        x_labels: list[str] = []
        if isinstance(data.get("x_ticks"), list) and any(data["x_ticks"]):
            x_labels = [str(t) for t in data["x_ticks"]]
        elif isinstance(data.get("timestamps"), list) and data["timestamps"]:
            ts_list = data["timestamps"]
            n_ts = len(ts_list)
            tick_cnt = min(6, n_ts)
            for ti in range(tick_cnt):
                pos = 0 if tick_cnt == 1 else int(round(ti * (n_ts - 1) / float(tick_cnt - 1)))
                ts = str(ts_list[pos])
                x_labels.append(ts[11:16] if len(ts) >= 16 else ts[:10])

        x_axis_parts: list[str] = []
        if x_labels:
            for idx, lbl in enumerate(x_labels):
                xx = map_x(idx, len(x_labels))
                x_axis_parts.append(
                    f'<text x="{xx:.1f}" y="{self.HEIGHT - self.PAD_BOTTOM + 22}" '
                    f'text-anchor="middle" font-size="11" fill="#475569">{escape(lbl)}</text>'
                )

        # Vẽ từng đường dữ liệu (polyline + vùng đổ bóng nhẹ khi vẽ đơn đại lượng)
        line_parts: list[str] = []
        legend_parts: list[str] = []
        for s_idx, (_key, lbl, unit, color, vals) in enumerate(series_list):
            if vals:
                coords = [f"{map_x(i, len(vals)):.1f},{map_y(v):.1f}" for i, v in enumerate(vals)]
                poly_pts = " ".join(coords)
                if len(series_list) == 1:
                    base_y = self.PAD_TOP + plot_h
                    first_x = map_x(0, len(vals))
                    last_x = map_x(len(vals) - 1, len(vals))
                    area_pts = f"{first_x:.1f},{base_y:.1f} {poly_pts} {last_x:.1f},{base_y:.1f}"
                    line_parts.append(
                        f'<polygon points="{area_pts}" fill="{color}" fill-opacity="0.12"/>'
                    )
                line_parts.append(
                    f'<polyline fill="none" stroke="{color}" stroke-width="2.6" '
                    f'stroke-linejoin="round" stroke-linecap="round" points="{poly_pts}"/>'
                )
                # Chấm tròn nổi bật tại điểm đo cuối cùng (giá trị hiện tại nhất)
                lx = map_x(len(vals) - 1, len(vals))
                ly = map_y(vals[-1])
                line_parts.append(
                    f'<circle cx="{lx:.1f}" cy="{ly:.1f}" r="4.5" fill="{color}" stroke="#ffffff" stroke-width="1.5"/>'
                )

            # Chú giải (Legend) trên thanh đầu
            leg_x = self.PAD_LEFT + s_idx * 210
            legend_parts.append(
                f'<rect x="{leg_x}" y="46" width="12" height="12" rx="3" fill="{color}"/>'
                f'<text x="{leg_x + 18}" y="56" font-size="12" fill="#1e293b">'
                f'{escape(lbl)} ({escape(unit)})</text>'
            )

        # Dòng tóm tắt thống kê ở chân ảnh
        stats_line = f"Nguồn: {source_tag} | Khoảng: {range_label}"
        if metric != "all" and isinstance(data.get("stats"), dict):
            st = data["stats"]
            if st.get("min") is not None:
                stats_line = (
                    f"Min: {st['min']} | Avg: {st['avg']} | Max: {st['max']} | "
                    f"Mới nhất: {st['last']}   •   {stats_line}"
                )
        empty_notice = (
            ""
            if has_data
            else (
                f'<text x="{self.WIDTH / 2:.1f}" y="{self.PAD_TOP + plot_h / 2:.1f}" '
                'text-anchor="middle" font-size="14" fill="#64748b">'
                "Chưa có bản ghi cảm biến trong khoảng thời gian đã chọn</text>"
            )
        )

        return (
            f'<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.WIDTH}" height="{self.HEIGHT}" '
            f'viewBox="0 0 {self.WIDTH} {self.HEIGHT}" font-family="Segoe UI, Arial, sans-serif">\n'
            f'  <rect width="100%" height="100%" rx="10" fill="#ffffff" stroke="#cbd5e1" stroke-width="1"/>\n'
            f'  <text x="{self.PAD_LEFT}" y="30" font-size="17" font-weight="700" fill="#0f172a">{escape(title)}</text>\n'
            f'  <text x="{self.WIDTH - self.PAD_RIGHT}" y="30" text-anchor="end" font-size="11" fill="#64748b">'
            f'Số điểm: {int(data.get("count", 0))}</text>\n'
            f'  {"".join(legend_parts)}\n'
            f'  <rect x="{self.PAD_LEFT}" y="{self.PAD_TOP}" width="{plot_w}" height="{plot_h}" fill="#f8fafc" stroke="#cbd5e1"/>\n'
            f'  {"".join(grid_parts)}\n'
            f'  {"".join(line_parts)}\n'
            f'  {empty_notice}\n'
            f'  {"".join(x_axis_parts)}\n'
            f'  <text x="{self.PAD_LEFT}" y="{self.HEIGHT - 12}" font-size="11" fill="#334155">{escape(stats_line)}</text>\n'
            f'</svg>\n'
        )
