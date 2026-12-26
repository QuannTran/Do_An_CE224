# Graph Report - Orangepizero3w  (2026-11-30)

## Corpus Check
- 59 files · ~143,034 words
- Verdict: corpus is large enough that graph structure adds value.
- Unclassified: 15 file(s) not represented in the graph (top: (none) 5, .dts 4, .service 4)

## Summary
- 600 nodes · 1407 edges · 29 communities (15 shown, 14 thin omitted)
- Extraction: 94% EXTRACTED · 6% INFERRED · 0% AMBIGUOUS · INFERRED: 82 edges (avg confidence: 0.86)
- Token cost: 0 input · 0 output

## Community Hubs (Navigation)
- HMI GPIO Buttons & Main Loop
- Integration & Reboot Verification Suite
- C11 TCP Gateway & jsmn Parser
- Flask Web API & IPC Bridge
- LVGL 10-Screen UI & IPC Client
- SQLite WAL Database Manager
- IPC ABI v2 & Sensor Diagnostics
- Web Read-Only SQLite Repository
- Design System & LCD/Web Docs
- ILI9341 Buffered SPI DMA Driver
- CE224 v2 Architecture & Systemd Units
- Web Frontend Controller (app.js)
- Flask TDD Unit Test Suite
- FIPS 198-1 HMAC-SHA256 Auth
- Offline Interactive SVG Chart Engine
- Device Tree Overlays & Board Provisioning
- CI/CD Auto-Rollback Pipeline
- ESP32 Dead-Man Switch Contract
- Forensic Audit & Reading Order
- SPI Signal Integrity & REG_DISPON
- Board Deploy Script
- Board Provisioning Script
- Orange Pi Zero 3W Target Spec
- SSOT Repository Cleanup
- Deploy IaC Overview
- SQLite Zero-Flash-Wear Overview
- TCP Edge Gateway Overview

## God Nodes (most connected - your core abstractions)
1. `create_app()` - 36 edges
2. `main()` - 24 edges
3. `DatabaseManager` - 20 edges
4. `_err()` - 20 edges
5. `TestCe224WebFlask` - 20 edges
6. `handle_esp_json_frame()` - 19 edges
7. `main()` - 18 edges
8. `_ok()` - 15 edges
9. `ui_screens_handle_button()` - 14 edges
10. `jsmntok_t` - 14 edges

## Surprising Connections (you probably didn't know these)
- `systemd/ce224-hmi.service (DevicePolicy=closed, Fault-Isolated from DB)` --conceptually_related_to--> `ce224-hmi.service (Service 3: LVGL v9.2.2 HMI)`  [INFERRED]
  systemd/flow-work.md → flow-work.md
- `Web HMI HTML5 App Shell & Navigation` --conceptually_related_to--> `UI Anti-Patterns & Pre-Delivery Checklist`  [INFERRED]
  web_flask/templates/index.html → design-system/ce224-smart-irrigation/MASTER.md
- `test_abi_and_crc()` --calls--> `ce224_crc32()`  [INFERRED]
  tcp/test_tcp_unit.c → hmi_lvgl/inc/ce224_ipc.h
- `systemd/ce224-tcp.service (Starts First, WatchdogSec=30)` --conceptually_related_to--> `ce224-tcp.service (Service 1: Edge Gateway)`  [INFERRED]
  systemd/flow-work.md → flow-work.md
- `ili9341_demo Standalone LCD Diagnostic Tool` --conceptually_related_to--> `ce224_hmi LVGL HMI Process`  [EXTRACTED]
  ili9341_demo/flow-work.md → hmi_lvgl/flow-work.md

## Import Cycles
- None detected.

## Hyperedges (group relationships)
- **Safety-Critical Direct Control Plane** — flow_work_ce224_hmi_service, readme_ctrl_sock, flow_work_ce224_tcp_service, readme_esp32_node [EXTRACTED 1.00]
- **Single-Writer C11 Atomic SHM & tmpfs Telemetry Plane** — flow_work_ce224_tcp_service, readme_shm_128b, readme_live_state_json, flow_work_ce224_hmi_service [EXTRACTED 1.00]
- **Non-Root ce224 CIS Hardening & Provisioning Stack** — deploy_flow_work_udev_rules, deploy_flow_work_tmpfiles_conf, deploy_flow_work_install_board_sh, systemd_flow_work_cis_hardening [EXTRACTED 1.00]
- **ILI9341/ILI9342 Userspace SPI Display Stack** — hmi_lvgl_flow_work_ili9341_dma, ili9341_demo_flow_work_wire_timing, ili9341_demo_ili9431_work_pinout_a733, ili9341_demo_ili9431_work_ili9342_gram [EXTRACTED 1.00]
- **Bidirectional LCD & Web HMI Unix IPC Sync** — hmi_lvgl_flow_work_ctrl_sock, hmi_lvgl_flow_work_chart_crc32, web_flask_flow_work_live_state_ipc, web_flask_templates_index_control_tab [EXTRACTED 1.00]
- **CE224 Web HMI Stack & Design System** — design_system_ce224_smart_irrigation_master_design_system, web_flask_flow_work_offline_security_ui, web_flask_templates_index_shell, web_flask_requirements_flask_dep, web_flask_requirements_waitress_dep [EXTRACTED 1.00]

## Communities (29 total, 14 thin omitted)

### Community 0 - "HMI GPIO Buttons & Main Loop"
Cohesion: 0.06
Nodes (46): btn_config_t, btn_event_t, btn_id_t, btn_id_name(), btn_irq_deinit(), btn_irq_init(), btn_irq_inject(), btn_irq_pop() (+38 more)

### Community 1 - "Integration & Reboot Verification Suite"
Cohesion: 0.07
Nodes (26): check_system(), main(), read_shm(), seed_20_points(), watch_shm(), main(), read_shm_snapshot(), run_board_e2e_tests() (+18 more)

### Community 2 - "C11 TCP Gateway & jsmn Parser"
Cohesion: 0.09
Nodes (54): jsmn_alloc_token(), jsmn_fill_token(), jsmn_init(), jsmn_parse(), jsmn_parse_primitive(), jsmn_parse_string(), jsmn_parser, jsmnerr (+46 more)

### Community 3 - "Flask Web API & IPC Bridge"
Cohesion: 0.10
Nodes (31): _check_same_origin(), create_app(), api_charts(), api_control_mode(), api_control_motor(), api_db_export(), api_db_overview(), api_db_query() (+23 more)

### Community 4 - "LVGL 10-Screen UI & IPC Client"
Cohesion: 0.11
Nodes (41): ce224_chart_type_t, ipc_event_t, detach_shm(), ensure_runtime_dir(), ipc_deinit(), ipc_init(), ipc_poll_events(), ipc_read_chart_blob() (+33 more)

### Community 5 - "SQLite WAL Database Manager"
Cohesion: 0.09
Nodes (12): check_peer_cred(), compute_face_state(), DatabaseManager, main(), _normalize_hms(), pack_chart_blob(), sd_notify(), _sig_handler() (+4 more)

### Community 6 - "IPC ABI v2 & Sensor Diagnostics"
Cohesion: 0.09
Nodes (22): ce224_chart_blob_t, ce224_chart_status_t, ce224_crc32(), ce224_face_state_t, ce224_fault_code_t, ce224_shm_payload_t, ce224_shm_snapshot_t, ce224_shm_t (+14 more)

### Community 7 - "Web Read-Only SQLite Repository"
Cohesion: 0.10
Nodes (9): _calc_stats(), Ce224DbRepo, _downsample_rows(), _normalize_hms(), _open_readonly(), _readonly_authorizer(), _sanitize_csv_cell(), SqlQueryError (+1 more)

### Community 8 - "Design System & LCD/Web Docs"
Cohesion: 0.09
Nodes (28): UI Anti-Patterns & Pre-Delivery Checklist, Dark-Tech & Status Green Color Palette, CE224 Smart Irrigation Design System Master, Dual-Backend Button IRQ Input, C11 Atomic Seqlock SHM Reader, ce224_hmi LVGL HMI Process, Atomic Chart Blob Reader with CRC32, Direct Pump Control via ctrl.sock (+20 more)

### Community 9 - "ILI9341 Buffered SPI DMA Driver"
Cohesion: 0.15
Nodes (22): ili9341_dma_config_t, ili9341_dma_stats_t, gpio_release(), gpio_req_out(), gpio_set(), hw_reset(), ili9341_dma_deinit(), ili9341_dma_flush_rect() (+14 more)

### Community 10 - "CE224 v2 Architecture & Systemd Units"
Cohesion: 0.11
Nodes (25): Fix 3: ESP32 AUTO Delegation & Zero 2s Flash Wear, Fix 6: Zero-Allocation jsmn JSON Tokenizer, Fix 2: Direct C-to-C Safety-Critical Control Path, Fix 5: Non-Root ce224, CIS Hardening, HMAC-SHA256 & Anti-Slowloris, Fix 4: Sensor Plausibility, CLOCK_MONOTONIC 15s Timeout & Clock Guard, Fix 1: Single-Writer C11 Atomic SHM & Orphan Inode Recovery, ce224-db.service (Service 2: SQLite WAL Manager), ce224-hmi.service (Service 3: LVGL v9.2.2 HMI) (+17 more)

### Community 11 - "Web Frontend Controller (app.js)"
Cohesion: 0.23
Nodes (24): clearChildren(), formatBytes(), formatDuration(), handleControlClick(), handleHmiKeyClick(), init(), initCharts(), initDatabaseTab() (+16 more)

### Community 13 - "FIPS 198-1 HMAC-SHA256 Auth"
Cohesion: 0.36
Nodes (12): ascii_tolower(), ce224_bytes_to_hex(), ce224_ct_hex_equal(), ce224_hmac_sha256(), ce224_sha256(), ce224_verify_sensor_hmac(), rotr32(), sha256_final() (+4 more)

### Community 14 - "Offline Interactive SVG Chart Engine"
Cohesion: 0.30
Nodes (9): clearEl(), createChartController(), computeRange(), getVisibleIndices(), inspectFromPointer(), render(), renderEmpty(), formatShortTs() (+1 more)

### Community 15 - "Device Tree Overlays & Board Provisioning"
Cohesion: 0.20
Nodes (10): Fix 9: 3 DT Overlays & Dual-Backend evdev/libgpiod v2, deploy/install_board.sh (Idempotent Board Provisioning), deploy/ce224-tmpfiles.conf (/run/ce224 & /var/lib/ce224), deploy/99-ce224.rules (Non-Root SPI/GPIO/Input Permissions), dts/ Device Tree Overlays (Allwinner A733 sun60iw2), dts/ce224-ds3231-rtc.dts (I2C DS3231 RTC on &twi0), dts/ce224-gpio-keys.dts (PD1..PD4 Linux Input Subsystem), dts/ce224-panel-ili9342.dts (DRM/KMS panel-mipi-dbi-spi on &spi3) (+2 more)

## Knowledge Gaps
- **39 isolated node(s):** `JSMN_ERROR_NOMEM`, `JSMN_ERROR_INVAL`, `JSMN_ERROR_PART`, `CE224 v2 Industrial Embedded Linux Architecture`, `Orange Pi Zero 3W (Allwinner A733 sun60iw2, Kernel 6.6.98)` (+34 more)
  These have ≤1 connection - possible missing edges or undocumented components. (Counts symbols only; 146 node(s) total have ≤1 connection when file, concept and rationale nodes are included.)
- **14 thin communities (<3 nodes) omitted from report** — run `graphify query` to explore isolated nodes.

## Suggested Questions
_Questions this graph is uniquely positioned to answer:_

- **Why does `TestCe224WebFlask` connect `Flask TDD Unit Test Suite` to `Integration & Reboot Verification Suite`?**
  _High betweenness centrality (0.045) - this node is a cross-community bridge._
- **Are the 2 inferred relationships involving `create_app()` (e.g. with `WebConfig` and `SqlQueryError`) actually correct?**
  _`create_app()` has 2 INFERRED edges - model-reasoned connections that need verification._
- **What connects `JSMN_ERROR_NOMEM`, `JSMN_ERROR_INVAL`, `JSMN_ERROR_PART` to the rest of the system?**
  _39 weakly-connected nodes found - possible documentation gaps or missing edges._
- **Should `HMI GPIO Buttons & Main Loop` be split into smaller, more focused modules?**
  _Cohesion score 0.06293706293706294 - nodes in this community are weakly interconnected._
- **Why does `create_app()` connect `Flask Web API & IPC Bridge` to `Integration & Reboot Verification Suite`, `Web Read-Only SQLite Repository`?**
  _High betweenness centrality (0.045) - this node is a cross-community bridge._
- **Should `Integration & Reboot Verification Suite` be split into smaller, more focused modules?**
  _Cohesion score 0.0741687979539642 - nodes in this community are weakly interconnected._
- **Should `C11 TCP Gateway & jsmn Parser` be split into smaller, more focused modules?**
  _Cohesion score 0.0904283447911158 - nodes in this community are weakly interconnected._