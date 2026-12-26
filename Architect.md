# 🏗️ Architect — Kiến Trúc Hệ Thống Tự Động Tưới Cây (CE224)

> **Phiên bản tài liệu:** v1.0  
> **Ngày:** Friday, 16/10/2026  
> **Kiến trúc:** Multi-MCU Heterogeneous Embedded IoT System

---

## 1. Tổng Quan Kiến Trúc (System Overview)

Hệ thống gồm **3 tier** xử lý độc lập, kết nối theo mô hình pipeline:

```
┌─────────────────────────────────────────────────────────────────────┐
│                        PHYSICAL WORLD                               │
│  [Đất]──[LM393]──┐                                                  │
│  [Không khí]──[DHT22]──┤  ESP32CH340  ├──(WiFi TCP)──┐             │
│  [Máy bơm 5V] ◄──────────────────────────────────────┤             │
└────────────────────────────────────────────────────────┼────────────┘
                                                         │
                                              ┌──────────▼──────────┐
                                              │   LicheeRV Nano     │
                                              │  (RISC-V Linux)     │
                                              │  ┌───────────────┐  │
                                              │  │   server.c    │  │
                                              │  │  (TCP Server) │  │
                                              │  └──────┬────────┘  │
                                              │         │ IPC/Pipe  │
                                              │  ┌──────▼────────┐  │
                                              │  │database_mgr.py│  │
                                              │  │  (SQLite DB)  │  │
                                              │  └───────────────┘  │
                                              └──────────┬──────────┘
                                                         │ UART
                                              ┌──────────▼──────────┐
                                              │   STM32F103C8T6     │
                                              │  ┌───────────────┐  │
                                              │  │  Display Ctrl │  │
                                              │  │  Button Input │  │
                                              │  │  Motor Ctrl   │  │
                                              │  └───────────────┘  │
                                              │    LCD-TFT │ Motor   │
                                              └────────────┴─────────┘
```

---

## 2. Phần Cứng (Hardware Architecture)

### 2.1 Sơ Đồ Kết Nối Tổng Thể

```
                        ┌──────── 5V PSU ────────┐
                        │                        │
              ┌─────────┴──────┐      ┌──────────┴──────────┐
              │  ESP32CH340    │      │    LicheeRV Nano     │
              │                │      │    (RISC-V SG2002)   │
              │  GPIO34──DHT22 │      │                      │
              │  GPIO35──LM393 │      │  UART0 TX/RX         │
              │  WiFi Module   │      │  (to STM32)          │
              │                │      │  Ethernet/WiFi       │
              └──────WiFi──────┘      └──────────┬───────────┘
                    TCP/IP                        │ UART
                                      ┌───────────┴────────────┐
                                      │   STM32F103C8T6        │
                                      │                        │
                                      │  USART1 ─── LicheeRV  │
                                      │  SPI1   ─── LCD TFT   │
                                      │  GPIO   ─── 4 Buttons  │
                                      │  GPIO   ─── Motor Pump │
                                      └────────────────────────┘
```

### 2.2 Danh Sách Linh Kiện & Thông Số

| Linh kiện | Vai trò | Interface | Điện áp | Ghi chú |
|---|---|---|---|---|
| **ESP32CH340** | Data acquisition node | WiFi, GPIO | 3.3V/5V | CH340 = USB-UART chip onboard |
| **STM32F103C8T6** | HMI + Motor control | USART, SPI, GPIO | 3.3V | 72MHz, 64KB Flash, 20KB RAM |
| **LicheeRV Nano** | Edge gateway + Database | Ethernet/WiFi, UART | 5V | RISC-V SG2002, chạy Linux |
| **DHT22** | Nhiệt độ + Độ ẩm không khí | 1-Wire (Single GPIO) | 3.3V/5V | Range: -40~80°C, 0~100%RH |
| **LM393** | Độ ẩm đất | Analog (ADC) / Digital | 3.3V/5V | Cần đọc ADC để ra % thay vì chỉ digital |
| **Máy bơm 5V** | Bơm nước | GPIO + MOSFET/Relay | 5V | Cần driver mạch (MOSFET hoặc relay) |
| **LCD-TFT** | Hiển thị HMI | SPI | 3.3V | Thường dùng ILI9341 320×240 |
| **Nguồn 5V** | Cấp điện toàn hệ thống | — | 5V ≥ 2A | LicheeRV cần ~1A, pump cần ~0.5A |

### 2.3 Kết Nối Chi Tiết ESP32 ↔ Cảm Biến

```
ESP32CH340 Pin Map:
├── GPIO34 (ADC1_CH6)  ──── DHT22 DATA pin (+ 10kΩ pull-up to 3.3V)
├── GPIO35 (ADC1_CH7)  ──── LM393 AO (Analog Output) → % moisture
├── GPIO32 (Digital)   ──── LM393 DO (Digital Output) → threshold trigger
├── 3.3V               ──── DHT22 VCC, LM393 VCC
├── GND                ──── DHT22 GND, LM393 GND
└── Onboard WiFi       ──── AP/Station mode → TCP Client → LicheeRV Nano
```

### 2.4 Kết Nối Chi Tiết STM32 ↔ Ngoại Vi

```
STM32F103C8T6 Pin Map:
├── USART1_TX (PA9)   ──── LicheeRV UART RX
├── USART1_RX (PA10)  ──── LicheeRV UART TX
├── SPI1_SCK  (PA5)   ──── LCD TFT SCK
├── SPI1_MOSI (PA7)   ──── LCD TFT MOSI
├── PA4  (CS)         ──── LCD TFT CS
├── PA3  (DC/RS)      ──── LCD TFT DC
├── PA2  (RESET)      ──── LCD TFT RESET
├── PB0  (GPIO OUT)   ──── MOSFET Gate → Máy bơm 5V
├── PB8  (GPIO IN)    ──── Nút UP (INPUT_PULLUP)
├── PB9  (GPIO IN)    ──── Nút DOWN (INPUT_PULLUP)
├── PB10 (GPIO IN)    ──── Nút OK (INPUT_PULLUP)
└── PB11 (GPIO IN)    ──── Nút ESC (INPUT_PULLUP)
```

---

## 3. Kiến Trúc Phần Mềm (Software Architecture)

### 3.1 Tổng Quan Phân Tầng Phần Mềm

```
┌─────────────────────────────────────────────────────────────────┐
│                     APPLICATION LAYER                           │
│  [Auto-Watering Logic] [Chart Request] [Menu Navigation]        │
├─────────────────────────────────────────────────────────────────┤
│                     MIDDLEWARE LAYER                            │
│  [JSON Parser] [UART Protocol] [SQLite ORM] [Chart Generator]  │
├─────────────────────────────────────────────────────────────────┤
│                     COMMUNICATION LAYER                         │
│  [TCP Socket (WiFi)] [UART Driver] [IPC Pipe/Socket]           │
├─────────────────────────────────────────────────────────────────┤
│                     HARDWARE ABSTRACTION LAYER                  │
│  [DHT22 Driver] [LM393 ADC Driver] [SPI LCD Driver] [GPIO]    │
└─────────────────────────────────────────────────────────────────┘
```

---

## 4. Node 1: ESP32CH340 — Data Acquisition Node

### 4.1 Chức Năng

- Đọc DHT22 (nhiệt độ + độ ẩm không khí) định kỳ
- Đọc LM393 qua ADC (độ ẩm đất, ra %)
- Đóng gói dữ liệu thành JSON
- Gửi JSON qua TCP đến LicheeRV Nano

### 4.2 Cấu Trúc Phần Mềm ESP32

```
esp32_firmware/
├── main/
│   ├── main.c                  # Entry point, task creation
│   ├── sensor_task.c           # DHT22 + LM393 reading loop
│   ├── wifi_manager.c          # WiFi connect + reconnect logic
│   ├── tcp_client.c            # TCP socket to LicheeRV Nano
│   ├── json_builder.c          # JSON serialization
│   └── config.h                # IP, port, sampling interval
```

### 4.3 Luồng Hoạt Động ESP32

```
POWER ON
    │
    ▼
WiFi Connect (Station Mode)
    │── FAIL ──► Retry với exponential backoff
    │
    ▼
TCP Connect to LicheeRV_IP:PORT
    │── FAIL ──► Retry after 5s
    │
    ▼
┌──────────────────────────────────┐
│  MAIN LOOP (mỗi 5 giây)         │
│                                  │
│  1. Đọc DHT22 → temp, humidity   │
│  2. Đọc ADC LM393 → soil_pct    │
│  3. Lấy timestamp (NTP hoặc RTC) │
│  4. Build JSON payload           │
│  5. Gửi qua TCP socket           │
│  6. Kiểm tra ACK từ server       │
│  7. Nếu mất kết nối → reconnect  │
└──────────────────────────────────┘
```

### 4.4 JSON Payload Format

```json
{
  "device_id": "ESP32_NODE_01",
  "timestamp": "2026-10-16T09:07:36+07:00",
  "sensors": {
    "temperature":  27.5,
    "air_humidity":  65.2,
    "soil_humidity": 38.0
  },
  "checksum": "A3F2"
}
```

---

## 5. Node 2: LicheeRV Nano — Edge Gateway & Data Manager

### 5.1 Tổng Quan

LicheeRV Nano chạy Linux nhẹ (OpenWRT hoặc Buildroot) với 2 tiến trình chính:
- **`server.c`** (compiled binary): TCP Server + UART Bridge + Logic điều phối
- **`database_manager.py`**: Quản lý SQLite + Sinh biểu đồ

### 5.2 Cấu Trúc File

```
licheerv_nano/
├── server.c                    # Main gateway process (C)
├── database_manager.py         # DB + chart generation (Python)
├── protocol.h                  # UART frame definitions
├── Makefile                    # Cross-compile cho RISC-V
├── db/
│   └── sensor_data.db          # SQLite database file
├── charts/
│   └── (generated chart images)
└── config/
    └── config.json             # Ports, thresholds, paths
```

### 5.3 `server.c` — Chi Tiết Logic

```
server.c chạy các thread song song:

Thread 1: TCP_SERVER_THREAD
    ├── Listen trên port TCP (ví dụ: 8080)
    ├── Accept connection từ ESP32
    ├── Nhận JSON string
    ├── Parse JSON → struct SensorData
    ├── Ghi shared memory / message queue → DB_THREAD
    ├── Ghi shared memory → UART_FORWARD_THREAD
    └── Gửi ACK về ESP32

Thread 2: DB_MANAGER_THREAD
    ├── Nhận SensorData từ TCP_SERVER_THREAD (via message queue)
    ├── Gọi database_manager.py qua popen() hoặc IPC socket
    │   └── Truyền JSON data để lưu vào SQLite
    └── Nhận response (OK / ERROR)

Thread 3: UART_FORWARD_THREAD
    ├── Luôn chạy nền
    ├── Lấy data mới nhất từ shared memory
    ├── Build UART frame (sensor data)
    ├── Gửi qua /dev/ttyS0 (UART port)
    └── Nhận lệnh từ STM32 (motor ON/OFF, chart request)

Thread 4: COMMAND_HANDLER_THREAD
    ├── Xử lý lệnh nhận được từ STM32 qua UART:
    │   ├── CMD_MOTOR_ON  → gọi hàm bật motor (qua GPIO hoặc relay)
    │   ├── CMD_MOTOR_OFF → tắt motor
    │   ├── CMD_CHART_TEMP → gọi DB_MANAGER generate chart nhiệt độ
    │   ├── CMD_CHART_HUMID → chart độ ẩm không khí
    │   └── CMD_CHART_SOIL → chart độ ẩm đất
    └── Sau khi có chart → gửi file ảnh qua UART (chunked transfer)

Logic khuôn mặt (face_state):
    ├── soil_humidity < 30%  → FACE_SAD (cây đang khát)
    ├── soil_humidity 30-60% → FACE_NORMAL
    ├── soil_humidity > 60%  → FACE_HAPPY (cây đủ nước)
    └── temperature > 35°C   → FACE_HOT (cây nóng)
    → Gửi face_state kèm theo UART data frame
```

### 5.4 `database_manager.py` — Chi Tiết Logic

```python
# Chức năng chính:
# 1. Nhận data từ server.c (qua stdin / IPC socket / HTTP local)
# 2. Lưu vào SQLite
# 3. Generate biểu đồ theo yêu cầu
# 4. Trả về đường dẫn file ảnh

# Database Schema:
# Table: sensor_readings
#   id          INTEGER PRIMARY KEY AUTOINCREMENT
#   timestamp   TEXT NOT NULL (ISO 8601)
#   temperature REAL NOT NULL
#   air_humidity REAL NOT NULL
#   soil_humidity REAL NOT NULL
#   face_state  INTEGER NOT NULL  (0=sad, 1=normal, 2=happy, 3=hot)
#   created_at  DATETIME DEFAULT CURRENT_TIMESTAMP

# Chart generation dùng matplotlib:
# - Trục X: thời gian (00:00 → hiện tại)
# - Trục Y: giá trị (0-100 cho %, 0-50 cho °C)
# - Output: PNG 320×240 pixels (khớp với màn hình TFT)
# - Dùng lightweight backend: matplotlib.use('Agg')
```

### 5.5 SQLite Schema Chi Tiết

```sql
-- Bảng chính lưu dữ liệu cảm biến
CREATE TABLE IF NOT EXISTS sensor_readings (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    timestamp     TEXT    NOT NULL,
    temperature   REAL    NOT NULL,
    air_humidity  REAL    NOT NULL,
    soil_humidity REAL    NOT NULL,
    face_state    INTEGER NOT NULL DEFAULT 1,
    created_at    DATETIME DEFAULT CURRENT_TIMESTAMP
);

-- Index để query theo ngày nhanh
CREATE INDEX IF NOT EXISTS idx_timestamp ON sensor_readings(timestamp);
CREATE INDEX IF NOT EXISTS idx_created_at ON sensor_readings(created_at);

-- Bảng log sự kiện tưới
CREATE TABLE IF NOT EXISTS watering_log (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    start_time  TEXT    NOT NULL,
    end_time    TEXT,
    mode        TEXT    NOT NULL,  -- 'MANUAL' hoặc 'AUTO'
    trigger_humidity REAL          -- Độ ẩm đất lúc bắt đầu tưới
);
```

### 5.6 IPC Flow giữa server.c và database_manager.py

```
[server.c] ──(stdin pipe / Unix socket)──► [database_manager.py]
                                                    │
Request (JSON line):                                ▼
{"action": "insert",                         Lưu vào SQLite
 "data": {...sensor_data...}}
                                           hoặc
{"action": "chart",                         Generate PNG
 "type": "temperature",                     trả về path
 "date": "2026-10-16"}
                                                    │
Response (JSON line):                               ▼
{"status": "ok", "path": "/tmp/chart_temp.png"}
         hoặc
{"status": "error", "msg": "..."}
```

---

## 6. UART Protocol — LicheeRV Nano ↔ STM32F103

### 6.1 Thông Số Vật Lý

| Thông số | Giá trị |
|---|---|
| **Baudrate** | 115200 bps |
| **Data bits** | 8 |
| **Parity** | None |
| **Stop bits** | 1 |
| **Flow control** | None |
| **Voltage** | 3.3V (TTL) |

### 6.2 Frame Format

```
┌──────┬────────┬──────────┬──────────────────────┬──────────┬──────┐
│ STX  │ CMD_ID │  LENGTH  │       PAYLOAD        │  CRC16   │ ETX  │
│ 1 B  │  1 B   │   2 B    │       N Bytes        │  2 B     │ 1 B  │
│ 0xAA │        │ (LE)     │                      │  (LE)    │ 0x55 │
└──────┴────────┴──────────┴──────────────────────┴──────────┴──────┘
```

### 6.3 Bảng Lệnh (Command Table)

| CMD_ID | Tên | Hướng | Payload | Mô tả |
|---|---|---|---|---|
| `0x01` | `SENSOR_DATA` | LicheeRV → STM32 | JSON string | Real-time sensor + face_state |
| `0x02` | `CHART_REQUEST` | STM32 → LicheeRV | `{type: 1B, date: 10B}` | Yêu cầu biểu đồ |
| `0x03` | `CHART_CHUNK` | LicheeRV → STM32 | `{chunk_idx:2B, total:2B, data:NB}` | Chunk ảnh biểu đồ |
| `0x04` | `CHART_END` | LicheeRV → STM32 | `{date_str: 10B}` | Kết thúc truyền ảnh + ngày tháng |
| `0x05` | `MOTOR_CMD` | STM32 → LicheeRV | `{state: 1B}` | 0x00=OFF, 0x01=ON |
| `0x06` | `ACK` | Cả hai | `{cmd_id: 1B, status: 1B}` | Xác nhận lệnh |
| `0x07` | `DATETIME_SYNC` | LicheeRV → STM32 | `{unix_ts: 4B}` | Đồng bộ thời gian |

### 6.4 SENSOR_DATA Payload Format

```json
{
  "t":  27.5,
  "h":  65.2,
  "s":  38.0,
  "f":  0,
  "ts": "09:07:36"
}
```
> *Dùng key ngắn để giảm kích thước frame qua UART*

---

## 7. Node 3: STM32F103C8T6 — HMI & Control Node

### 7.1 Chức Năng

- Nhận data UART từ LicheeRV → hiển thị real-time trên LCD-TFT
- Xử lý 4 nút bấm (UP/DOWN/OK/ESC) → điều hướng menu
- Gửi lệnh motor qua UART về LicheeRV
- Nhận và hiển thị ảnh biểu đồ từ LicheeRV

### 7.2 Cấu Trúc Phần Mềm STM32

```
stm32_firmware/
├── Core/
│   ├── main.c                  # Khởi tạo, vòng lặp chính
│   ├── Src/
│   │   ├── menu_manager.c      # State machine menu
│   │   ├── display_driver.c    # LCD TFT ILI9341 driver
│   │   ├── uart_handler.c      # UART RX/TX + frame parser
│   │   ├── button_handler.c    # Debounce + event detection
│   │   ├── chart_renderer.c    # Nhận chunk → render PNG lên TFT
│   │   ├── motor_controller.c  # GPIO điều khiển máy bơm
│   │   └── rtc_manager.c       # RTC + hiển thị ngày giờ
│   └── Inc/
│       ├── menu_states.h       # Enum các trạng thái menu
│       └── protocol.h          # Định nghĩa UART frame
```

### 7.3 State Machine Menu Toàn Bộ

```
                    ┌──────────────────────────┐
                    │        IDLE SCREEN        │
                    │  Temp | Humidity | Soil   │
                    │  [Face Icon]              │
                    │  Fri 16/10/2026 09:07:36  │
                    └──────────┬───────────────┘
                               │ OK pressed
                               ▼
                    ┌──────────────────────────┐
                    │        MAIN MENU          │
                    │  > Xem Data               │
                    │    Tưới Cây               │
                    └──────────┬───────────────┘
                  UP/DOWN ─────┘───── OK pressed
                    │                   │
              ┌─────┴──────┐   ┌───────┴───────┐
              │ [Xem Data] │   │  [Tưới Cây]   │
              └─────┬──────┘   └───────┬───────┘
                    │ OK               │ OK
                    ▼                  ▼
           ┌─────────────┐    ┌─────────────────┐
           │ CHART MENU  │    │  WATERING MENU  │
           │ > Nhiệt độ  │    │  > Thủ công     │
           │   Ẩm KK     │    │    Tự động      │
           │   Ẩm Đất    │    └────────┬────────┘
           └──────┬───────┘            │ OK
                  │ OK          ┌──────┴──────┐
                  ▼             ▼             ▼
           ┌──────────┐  ┌──────────┐  ┌──────────┐
           │"Vui lòng │  │  MANUAL  │  │   AUTO   │
           │ chờ..."  │  │ WATERING │  │ WATERING │
           │   ···    │  │          │  │          │
           └──────┬───┘  └──────────┘  └──────────┘
                  │
                  ▼
           ┌──────────────┐
           │ CHART VIEW   │
           │ [Chart Image]│
           │ Fri 16/10/26 │
           └──────────────┘

  ESC ở bất kỳ màn hình nào → quay về màn hình cha
```

### 7.4 IDLE Screen Layout (LCD 320×240)

```
┌────────────────────────────────┐  Y=0
│     🌡️ 27.5°C  💧 65.2%       │  Y=20  (Nhiệt độ, Ẩm KK)
│     🌱 Ẩm đất: 38.0%          │  Y=45  (Độ ẩm đất)
├────────────────────────────────┤  Y=70
│                                │
│         (⌒‿⌒) NORMAL          │  Y=120 (Khuôn mặt 60×60px)
│                                │
├────────────────────────────────┤  Y=190
│  Friday, 16/10/2026            │  Y=210
│  09:07:36                      │  Y=230
└────────────────────────────────┘  Y=240
```

### 7.5 Chart Screen Layout (LCD 320×240)

```
┌────────────────────────────────┐  Y=0
│     Biểu Đồ Nhiệt Độ          │  Y=20  (Title, căn giữa, đậm)
├────────────────────────────────┤  Y=30
│                                │
│   [PNG Image 320×180 pixels]   │  Y=30~210 (chart từ database_mgr)
│                                │
├────────────────────────────────┤  Y=210
│  Friday, 16/10/2026            │  Y=225  (ngày tháng)
└────────────────────────────────┘  Y=240
```

### 7.6 Watering Screen Layout (LCD 320×240)

```
┌────────────────────────────────┐
│  AUTO  : [ON / OFF]            │  Y=20
│  Tưới  : [ON / OFF]            │  Y=50
├────────────────────────────────┤
│  🌡️ Nhiệt độ  : 27.5 °C       │  Y=90
│  💧 Ẩm KK     : 65.2 %        │  Y=115
│  🌱 Ẩm Đất    : 38.0 %        │  Y=140
├────────────────────────────────┤
│  [UP/DOWN] Chuyển chế độ       │  Y=180
│  [OK] Bật/Tắt tưới (thủ công) │  Y=200
│  [ESC] Quay lại               │  Y=220
└────────────────────────────────┘
```

---

## 8. Luồng Dữ Liệu Chi Tiết (Data Flow Diagrams)

### 8.1 Flow: Real-time Sensor Display

```
ESP32                 LicheeRV (server.c)         STM32
  │                          │                       │
  │──── TCP JSON ───────────►│                       │
  │                          │ Parse JSON            │
  │                          │ → shared_memory[]     │
  │◄─── ACK ─────────────────│                       │
  │                          │                       │
  │                          │ (UART_FORWARD_THREAD) │
  │                          │──── UART Frame ──────►│
  │                          │  CMD=0x01, sensor data│
  │                          │◄──── ACK ─────────────│
  │                          │                       │
  │                          │                       │ Update LCD
  │                          │                       │ Temp/Humid/Soil
  │                          │                       │ Face Icon
```

### 8.2 Flow: Chart Request & Transfer

```
STM32                 LicheeRV (server.c)      database_manager.py
  │                          │                          │
  │── UART CMD_CHART_TEMP ──►│                          │
  │                          │──── IPC Request ────────►│
  │                          │  {"action":"chart",      │
  │                          │   "type":"temperature"}  │
  │                          │                          │ Query SQLite
  │                          │                          │ matplotlib.plot()
  │                          │                          │ Save PNG 320×180
  │                          │◄─── IPC Response ────────│
  │                          │  {"path":"/tmp/chart.png"}
  │                          │                          │
  │                          │ Read PNG file            │
  │                          │ Chunk into 128B blocks   │
  │◄─── CMD_CHART_CHUNK ─────│ (per chunk, with ACK)   │
  │     (chunk 1/N)          │                          │
  │──── ACK ────────────────►│                          │
  │◄─── CMD_CHART_CHUNK ─────│                          │
  │     (chunk 2/N)          │                          │
  │     ...                  │                          │
  │◄─── CMD_CHART_END ───────│                          │
  │     (date string)        │                          │
  │                          │                          │
  │ Render PNG to TFT        │                          │
  │ Display date string      │                          │
```

### 8.3 Flow: Manual Watering

```
STM32 (Button OK)       LicheeRV (server.c)         Motor
  │                          │                          │
  │ User nhấn OK (Tưới ON)   │                          │
  │──── CMD_MOTOR_ON ───────►│                          │
  │                          │ Set GPIO/Relay ON ───────►│ PUMP ON
  │◄─── ACK ─────────────────│                          │
  │ Display: TuoiCay = ON    │                          │
  │                          │                          │
  │ User nhấn OK (Tưới OFF)  │                          │
  │──── CMD_MOTOR_OFF ──────►│                          │
  │                          │ Set GPIO/Relay OFF ──────►│ PUMP OFF
  │◄─── ACK ─────────────────│                          │
  │ Display: TuoiCay = OFF   │                          │
```

### 8.4 Flow: Auto Watering State Machine

```
                    ┌─────────────────┐
                    │   AUTO MODE ON  │
                    │   (Entry point) │
                    └────────┬────────┘
                             │
                   ┌─────────▼─────────┐
              ┌───►│   S0: IDLE        │◄───────────────────┐
              │    │   Motor = OFF     │                    │
              │    │   Monitor soil %  │                    │
              │    └─────────┬─────────┘                    │
              │              │                              │
              │    soil_humidity < 40%?                     │
              │              │ YES                          │
              │    ┌─────────▼─────────┐                    │
              │    │   S1: WATERING    │                    │
              │    │   Motor = ON      │                    │
              │    │   Monitor soil %  │                    │
              │    └─────────┬─────────┘                    │
              │              │                              │
              │    soil_humidity > 80%? ──── YES ───────────┘
              │              │ NO
              └──────────────┘  (tiếp tục tưới)

  Trong mọi state:
  - Gửi SENSOR_DATA qua UART mỗi chu kỳ (real-time forwarding)
  - Gửi face_state kèm theo
```

---

## 9. Sơ Đồ Phần Mềm Tổng Thể (Software Component Diagram)

```
┌─────────────────────────────────────────────────────────────────────┐
│                         ESP32CH340                                  │
│  ┌───────────┐   ┌──────────┐   ┌────────────┐   ┌─────────────┐  │
│  │DHT22 Drv  │   │LM393 ADC │   │JSON Builder│   │TCP Client   │  │
│  └─────┬─────┘   └────┬─────┘   └─────┬──────┘   └──────┬──────┘  │
│        └──────────────┴───────────────┘                  │         │
│                        SensorData struct                  │         │
└──────────────────────────────────────────────────────────┼─────────┘
                                                      TCP/WiFi
┌──────────────────────────────────────────────────────────▼─────────┐
│                       LicheeRV Nano (Linux)                         │
│  ┌─────────────────────────────────────────────────────────────┐   │
│  │                        server.c                              │   │
│  │  ┌──────────────┐  ┌───────────────┐  ┌──────────────────┐ │   │
│  │  │TCP Server Thr│  │UART Forward Thr│  │Command Handler Thr│ │   │
│  │  └──────┬───────┘  └──────┬────────┘  └────────┬─────────┘ │   │
│  │         │                  │                    │            │   │
│  │         └──────────────────┴────────────────────┘            │   │
│  │                      Shared Memory / Msg Queue               │   │
│  └─────────────────────────┬───────────────────────────────────┘   │
│                       IPC (pipe/socket)                             │
│  ┌──────────────────────────▼──────────────────────────────────┐   │
│  │                  database_manager.py                         │   │
│  │  ┌────────────┐  ┌──────────────┐  ┌─────────────────────┐ │   │
│  │  │SQLite Write│  │SQLite Query  │  │matplotlib Chart Gen │ │   │
│  │  └────────────┘  └──────────────┘  └─────────────────────┘ │   │
│  └──────────────────────────────────────────────────────────────┘   │
└───────────────────────────────────────────────────────┬─────────────┘
                                                      UART 115200
┌──────────────────────────────────────────────────────▼─────────────┐
│                       STM32F103C8T6                                 │
│  ┌──────────────┐  ┌──────────────┐  ┌───────────────────────────┐ │
│  │UART Handler  │  │Button Handler│  │Menu State Machine         │ │
│  │Frame Parser  │  │(Debounce)    │  │(IDLE/MAIN/CHART/WATERING) │ │
│  └──────┬───────┘  └──────┬───────┘  └─────────────┬─────────────┘ │
│         │                  │                        │               │
│         └──────────────────┴────────────────────────┘               │
│                        System Event Queue                           │
│  ┌────────────────────────────────────────────────────────────────┐ │
│  │  ┌─────────────┐  ┌───────────────┐  ┌────────────────────┐  │ │
│  │  │Display Driver│  │Chart Renderer │  │Motor Controller    │  │ │
│  │  │(ILI9341 SPI) │  │(Chunked PNG) │  │(GPIO + MOSFET/Relay│  │ │
│  │  └─────────────┘  └───────────────┘  └────────────────────┘  │ │
│  └────────────────────────────────────────────────────────────────┘ │
│               │                  │                  │               │
│            LCD TFT           Chart Display       Máy Bơm 5V        │
└─────────────────────────────────────────────────────────────────────┘
```

---

## 10. Timing & Performance Analysis

### 10.1 Latency Budget

| Thao tác | Thời gian ước tính | Ghi chú |
|---|---|---|
| Đọc DHT22 | ~20ms | Protocol timing cố định |
| Đọc LM393 ADC | ~1ms | ESP32 ADC 12-bit |
| Build + Send JSON | ~5ms | TCP over WiFi |
| Parse JSON tại LicheeRV | ~2ms | cJSON library |
| Ghi SQLite | ~10ms | WAL mode |
| Forward UART frame | ~8ms | 100 bytes @ 115200 bps |
| STM32 update LCD | ~50ms | SPI + DMA |
| **End-to-end real-time latency** | **~100ms** | Chấp nhận được |

### 10.2 Chart Transfer Timing

| Thông số | Giá trị |
|---|---|
| Chart PNG 320×180, grayscale | ~15-20 KB (compressed) |
| UART 115200 bps | ~11,520 bytes/s |
| Thời gian transfer | ~1.5 - 2 giây |
| Chart PNG 320×180, color (RGB565) | ~115 KB (raw) |
| Thời gian transfer (raw) | ~10 giây → **cần compression** |

> **Khuyến nghị:** Dùng RLE hoặc PNG compressed, giải nén trên STM32 bằng thư viện libpng nhẹ hoặc custom decoder.

### 10.3 Chu Kỳ Lấy Mẫu Khuyến Nghị

| Sensor | Chu kỳ | Lý do |
|---|---|---|
| DHT22 | 5 giây | Min sampling: 0.5Hz theo datasheet |
| LM393 (ADC) | 5 giây | Đồng bộ với DHT22 |
| UART forward | 5 giây | Đồng bộ với nhận data |
| SQLite insert | 5 giây | ~17,280 records/ngày |
| Chart regenerate | On-demand | Chỉ khi STM32 yêu cầu |

---

## 11. Bảo Mật & Độ Tin Cậy (Security & Reliability)

### 11.1 Error Handling Matrix

| Lỗi | Hành vi xử lý | Recovery |
|---|---|---|
| ESP32 mất WiFi | Reconnect với backoff (1s, 2s, 4s, 8s...) | Auto |
| TCP connection drop | TCP reconnect sau 5s | Auto |
| DHT22 đọc lỗi | Dùng giá trị lần trước, retry 3 lần | Soft fail |
| SQLite write fail | Log error, retry | Soft fail |
| UART frame CRC mismatch | Gửi NACK, request retransmit | Protocol |
| STM32 UART timeout | Hiển thị "Mất kết nối..." | UI feedback |
| Chart file không tồn tại | Gửi error frame về STM32 | Error frame |

### 11.2 Watchdog Configuration

| Node | WDT Timeout | Kick interval |
|---|---|---|
| ESP32 | 30 giây | Mỗi lần gửi TCP thành công |
| STM32 | 10 giây | Mỗi lần nhận UART frame |
| LicheeRV | systemd watchdog | Ping mỗi 30 giây |

---

## 12. Deployment & Build

### 12.1 Build Environment

| Node | Toolchain | IDE |
|---|---|---|
| ESP32 | ESP-IDF v5.x (xtensa-esp32) | VSCode + ESP-IDF extension |
| STM32 | ARM GCC + STM32 HAL | STM32CubeIDE hoặc PlatformIO |
| LicheeRV `server.c` | RISC-V GCC cross-compiler | Terminal + Makefile |
| LicheeRV `database_manager.py` | Python 3.10+ | Trực tiếp trên board |

### 12.2 Dependency List

```
ESP32:        esp-idf, cJSON, dht22_driver
STM32:        STM32 HAL, ILI9341 driver, custom UART frame lib
LicheeRV C:   libc, pthread, cJSON
LicheeRV Py:  sqlite3 (stdlib), matplotlib, Pillow
```

### 12.3 Cấu Trúc Thư Mục Dự Án Đề Xuất

```
Do_An_CE224/
├── README.md
├── Architect.md              ← File này
├── Rating.md
├── Hardware/
│   ├── ESP32/
│   │   └── Schematic_*.pdf
│   └── LICHEERV_and_STM32/
│       └── Schematic_*.pdf
├── ESP32CH340/
│   ├── main/
│   │   ├── CMakeLists.txt
│   │   ├── main.c
│   │   ├── sensor_task.c/h
│   │   ├── wifi_manager.c/h
│   │   ├── tcp_client.c/h
│   │   └── json_builder.c/h
│   └── README.md
├── LicheeRV_Nano/
│   ├── server.c
│   ├── protocol.h
│   ├── Makefile
│   ├── database_manager.py
│   ├── db/
│   └── README.md
└── STM32F103C8T6/
    ├── Core/
    │   ├── main.c
    │   ├── menu_manager.c/h
    │   ├── display_driver.c/h
    │   ├── uart_handler.c/h
    │   ├── button_handler.c/h
    │   ├── chart_renderer.c/h
    │   └── motor_controller.c/h
    └── README.md
```

---

## 13. Tóm Tắt Kiến Trúc

| Thành phần | Công nghệ | Trách nhiệm |
|---|---|---|
| **ESP32CH340** | Embedded C, WiFi TCP, JSON | Thu thập cảm biến, truyền data |
| **LicheeRV Nano** | C (server), Python (DB+chart), Linux | Gateway, lưu trữ, xử lý logic, sinh chart |
| **STM32F103C8T6** | Embedded C, HAL, SPI, UART | HMI, điều khiển motor, hiển thị |
| **DHT22** | 1-Wire protocol | Nhiệt độ + Độ ẩm không khí |
| **LM393 + ADC** | Analog 0-3.3V | Độ ẩm đất (%) |
| **LCD TFT (ILI9341)** | SPI 20MHz | Giao diện người dùng 320×240 |
| **SQLite** | File-based RDBMS | Lưu lịch sử sensor |
| **matplotlib** | Python chart lib | Sinh biểu đồ PNG |
| **UART Protocol** | Binary frame + CRC16 | Truyền thông tin cậy LicheeRV↔STM32 |

> **Điểm đặc trưng của kiến trúc này:** Sử dụng LicheeRV Nano như một **Edge AI Gateway** — không chỉ bridge dữ liệu mà còn xử lý logic, lưu trữ cục bộ và sinh trực quan hóa ngay tại biên (edge), không cần cloud. Đây là mô hình **Edge Computing** phù hợp với xu hướng IoT hiện đại.
